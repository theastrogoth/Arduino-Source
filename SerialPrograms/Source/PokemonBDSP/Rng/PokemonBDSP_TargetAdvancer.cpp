/*  BDSP Target Advancer
 *
 *  From: https://github.com/PokemonAutomation/
 *
 */

#include <algorithm>
#include <chrono>
#include <utility>
#include "Common/Cpp/PrettyPrint.h"
#include "Pokemon/Pokemon_Strings.h"
#include "PokemonBDSP_BlinkHold.h"
#include "PokemonBDSP_RngCalibration.h"
#include "PokemonBDSP_TargetAdvancer.h"

namespace PokemonAutomation{
namespace NintendoSwitch{
namespace PokemonBDSP{

using namespace std::chrono_literals;
using namespace Pokemon;


//  A time margin to try to prevent dex scrolls from advancing too far past the target.
//  This is intended to leave enough time left to apply an offset to the RNG advances if needed
static double dex_align_seconds(uint8_t humanoids){
    return humanoids > 1 ? 30.0 * (humanoids + 2) : 0;
}

//  What a Pokedex trip does, for the log.
static std::string describe_dex_trip(const DexPlan& plan){
    return std::string(plan.kind == DexPlan::Kind::Scroll ? "Scrolling" : "Stepping")
        + " the " + STRING_POKEDEX + " " + std::to_string(plan.count) + " time(s).";
}


TargetAdvancer::TargetAdvancer(BlinkCollectionDisplay& collection_display, RngStateDisplay& state_display)
    : m_collection_display(collection_display)
    , m_state_display(state_display)
{}

void TargetAdvancer::reset_run(){
    m_humanoids_found = 0;
    m_dex.clear();
    m_dex_on_first = true;
    m_eye_box_drawn = false;
    m_slots_found.clear();
}

void TargetAdvancer::game_reloaded(){
    m_dex_on_first = true;
}

void TargetAdvancer::set_other_eyes(std::vector<BdspEyeTemplate> eyes){
    m_other_eyes = std::move(eyes);
    m_slots_found.clear();
}

void TargetAdvancer::reset_attempt(){
    m_callbacks.clear();
    m_watchers.clear();
    m_blink_config = BlinkRecoveryConfig();
    m_recovery = BlinkRecovery();
    m_humanoids = 1;
    forget_target();
    m_failure.clear();
}

void TargetAdvancer::forget_target(){
    m_first_press = 0;
    m_target_advance = 0;
    m_press_advance = 0;
    m_wait_seconds = 0;
    m_have_target = false;
    m_realigning = false;
    m_clock_trusted = true;
}

void TargetAdvancer::stop_watching(){
    m_callbacks.clear();
    m_watchers.clear();
}

bool TargetAdvancer::renumber(uint64_t new_base){
    m_state_display.rebase(new_base);
    m_state_display.set_advances(m_recovery.clock.anchor_advance);
    if (m_press_advance < new_base){
        return false;
    }
    m_press_advance -= new_base;
    m_target_advance -= new_base;
    return true;
}


bool TargetAdvancer::watch_player_eye(
    SingleSwitchProgramEnvironment& env, ProControllerContext& context,
    const ImageFloatBox& eye_box, const std::function<ImageFloatBox()>& draw_box,
    double minimum_steadiness
){
    m_eye_box = eye_box;
    std::function<ImageFloatBox()> draw;
    if (draw_box){
        draw = [&](){
            m_eye_box = draw_box();
            return m_eye_box;
        };
    }
    std::string failure;
    if (!start_eye_watcher(
        env, context, eye_box, draw, m_watchers, m_callbacks, failure, m_other_eyes, minimum_steadiness
    )){
        m_failure = "could not watch the player's eye: " + failure;
        if (draw_box){
            //  The box that was drawn did not work, so ask again next time.
            m_eye_box_drawn = false;
        }
        return false;
    }
    return true;
}

void TargetAdvancer::draw_eye_box(
    SingleSwitchProgramEnvironment& env, ProControllerContext& context,
    BoxOption& eye_box, BoxConfirmButton& use_box
){
    wait_for_drawn_box(
        env.logger(), env.console.overlay(), context,
        eye_box, use_box, std::chrono::minutes(10)
    );
    m_eye_box_drawn = true;
}

bool TargetAdvancer::watch_player_eye(
    SingleSwitchProgramEnvironment& env, ProControllerContext& context,
    BoxOption& eye_box, bool draw, BoxConfirmButton& use_box,
    double minimum_steadiness
){
    std::function<ImageFloatBox()> draw_box;
    if (draw && !m_eye_box_drawn){
        draw_box = [&](){
            draw_eye_box(env, context, eye_box, use_box);
            return (ImageFloatBox)eye_box;
        };
    }
    return watch_player_eye(env, context, (ImageFloatBox)eye_box, draw_box, minimum_steadiness);
}


bool TargetAdvancer::solve_state(
    SingleSwitchProgramEnvironment& env, ProControllerContext& context,
    const TargetAdvancerConfig& config
){
    //  The player rolls first in each tick.
    m_blink_config.slots = {0};
    m_blink_config.find_other_slots = false;
    std::vector<BdspEyeTemplate> eyes = player_eye(m_eye_box);
    eyes.insert(eyes.end(), m_other_eyes.begin(), m_other_eyes.end());
    if (!m_other_eyes.empty()){
        if (m_slots_found.size() == eyes.size()){
            m_blink_config.slots = m_slots_found;
        }else{
            m_blink_config.slots = eye_slots(eyes);
            m_blink_config.find_other_slots = true;
        }
    }
    if (config.humanoids != 0){
        m_blink_config.humanoids = config.humanoids;
    }else if (m_humanoids_found != 0){
        m_blink_config.humanoids = m_humanoids_found;
    }else{
        m_blink_config.humanoids = 1;
        m_blink_config.max_humanoids = config.max_auto_humanoids;
    }

    m_recovery = recover_state_or_find_eyes_again(
        env, context, eyes, m_watchers, m_callbacks, m_collection_display, m_blink_config
    );
    if (!m_recovery.success){
        m_failure = "could not determine the RNG state: " + m_recovery.failure_reason;
        return false;
    }
    uint8_t humanoids = m_recovery.clock.humanoids;
    if (config.humanoids == 0 && m_humanoids_found == 0){
        env.log_info("The blinks fit " + std::to_string(humanoids) + " character(s) rolling each tick.",
            COLOR_BLUE);
    }
    m_humanoids_found = humanoids;
    m_humanoids = humanoids;
    m_blink_config.humanoids = humanoids;
    m_blink_config.max_humanoids = 0;
    if (!m_other_eyes.empty()){
        m_slots_found = m_recovery.slots;
        m_blink_config.slots = m_recovery.slots;
        m_blink_config.find_other_slots = false;
    }

    log_rng_state(env.logger(), m_recovery);
    m_state_display.set_state(m_recovery.state, m_recovery.clock.anchor_advance);
    return true;
}


bool TargetAdvancer::start_attempt(
    SingleSwitchProgramEnvironment& env, ProControllerContext& context,
    const ImageFloatBox& eye_box, const TargetAdvancerConfig& config
){
    reset_attempt();
    return watch_player_eye(env, context, eye_box, nullptr)
        && solve_state(env, context, config);
}

bool TargetAdvancer::start_attempt(
    SingleSwitchProgramEnvironment& env, ProControllerContext& context,
    BoxOption& eye_box, bool draw, BoxConfirmButton& use_box, const TargetAdvancerConfig& config,
    double minimum_steadiness
){
    reset_attempt();
    return watch_player_eye(env, context, eye_box, draw, use_box, minimum_steadiness)
        && solve_state(env, context, config);
}

bool TargetAdvancer::start_attempt(
    SingleSwitchProgramEnvironment& env, ProControllerContext& context,
    BoxOption& eye_box, bool draw, BoxConfirmButton& use_box, const TargetAdvancerConfig& config,
    const BlinkSceneConfig& scene, const std::string& scene_name
){
    reset_attempt();
    m_eye_box = eye_box;
    bool still;
    bool drawing = draw && !m_eye_box_drawn;
    if (drawing){
        //  The old box may be in the wrong place, so it is not checked before drawing.
        still = draw_steady_eye_box(
            env, context,
            [&]{
                draw_eye_box(env, context, eye_box, use_box);
                return (ImageFloatBox)eye_box;
            },
            scene, scene_name, m_eye_box
        );
    }else{
        still = wait_for_blink_scene(env, context, player_eye(m_eye_box), scene, scene_name);
    }
    std::vector<BdspEyeTemplate> eyes = player_eye(m_eye_box);
    std::string failure;
    if (!still){
        m_failure = "the player never held still for the blinks";
    }else if (!watch_eyes(env, context, eyes, m_watchers, m_callbacks, failure)){
        m_failure = "could not watch the player's eye: " + failure;
    }else{
        return solve_state(env, context, config);
    }
    if (drawing){
        //  The box that was drawn did not work, so ask again next time.
        m_eye_box_drawn = false;
    }
    return false;
}


bool TargetAdvancer::find_state_after_press(
    SingleSwitchProgramEnvironment& env, ProControllerContext& context,
    uint64_t margin
){
    return find_state_from_press(env, context, margin, [&]{
        return watch_player_eye(env, context, m_eye_box, nullptr);
    });
}

bool TargetAdvancer::find_state_in_dialog(
    SingleSwitchProgramEnvironment& env, ProControllerContext& context,
    uint64_t margin
){
    return find_state_from_press(env, context, margin, [&]{
        //  Wait for the player to hold still, and don't close the dialogue box.
        BlinkSceneConfig scene;
        scene.press_retries = 3;
        scene.retry_press = [](ProControllerContext&){};
        std::vector<BdspEyeTemplate> eyes = player_eye(m_eye_box);
        if (!wait_for_blink_scene(env, context, eyes, scene, "Dialogue blinks")){
            m_failure = "the player never held still in the dialogue box";
            return false;
        }
        std::string failure;
        if (!watch_eyes(env, context, eyes, m_watchers, m_callbacks, failure)){
            m_failure = "could not watch the player's eye: " + failure;
            return false;
        }
        return true;
    });
}

bool TargetAdvancer::find_state_from_press(
    SingleSwitchProgramEnvironment& env, ProControllerContext& context,
    uint64_t margin, const std::function<bool()>& watch
){
    if (!m_recovery.success){
        m_failure = "there was no state to start from";
        return false;
    }
    BlinkRecovery before = m_recovery;
    double advances_per_second = m_humanoids / before.clock.tick_seconds;

    //  Search from the press, so only what came after it is generated.
    uint64_t search_from = m_press_advance;
    Xorshift128 rng(before.state);
    rng.advance(search_from);
    Xorshift128State pressed_state = rng.state();

    //  The player moved, so the eye is found again.
    stop_watching();
    if (!watch()){
        return false;
    }

    BlinkRecoveryConfig config = m_blink_config;
    config.reidentify_min_eyes = 1;
    config.reidentify_blinks = 8;
    config.max_reidentify_blinks = 24;
    config.reidentify_timeout = std::chrono::seconds(300);

    //  Look as far as the state can get before the timeout.
    uint64_t by_clock = before.clock.advance_at(current_time());
    uint64_t search_max = (by_clock > search_from ? by_clock - search_from : 0)
        + (uint64_t)((double)config.reidentify_timeout.count() * advances_per_second) + margin;

    m_collection_display.reset();
    BlinkRecovery placed = reidentify_state_from_blinks(
        env, context, m_watchers, m_callbacks, m_collection_display, config,
        pressed_state, 0, search_max
    );
    if (!placed.success){
        m_failure = "could not find the state again after the press: " + placed.failure_reason;
        return false;
    }
    uint64_t shift = 0;
    if (!advances_between(pressed_state, placed.state, search_max + m_humanoids, shift)){
        m_failure = "the state found after the press is not the one it started from";
        return false;
    }

    //  How many advances the press and the walk added on top of the blinks alone.
    WallClock now = current_time();
    int64_t added = (int64_t)(search_from + shift + placed.clock.advance_at(now))
        - (int64_t)before.clock.advance_at(now);
    env.log_info("Found the state again, " + std::to_string(added) + " advances past the blinks alone.", COLOR_BLUE);

    //  The new state starts a new numbering, and any target is forgotten.
    m_recovery = placed;
    forget_target();
    m_failure.clear();

    log_rng_state(env.logger(), m_recovery);
    m_state_display.rebase(search_from + shift);
    m_state_display.set_advances(m_recovery.clock.anchor_advance);
    return true;
}


uint64_t soonest_press(const BlinkRecovery& recovery, uint8_t humanoids, double lead_seconds){
    double advances_per_second = humanoids / recovery.clock.tick_seconds;
    uint64_t lead_advances = (uint64_t)(lead_seconds * advances_per_second) + 1;
    return recovery.clock.advance_at(current_time()) + lead_advances;
}

//  About how long one try at lining a target up with a press takes.
const double LINE_UP_SECONDS = 100;

//  Give up on an attempt after picking this many targets without reaching one.
const size_t MAX_TARGETS_PICKED = 10;

bool TargetAdvancer::find_target(
    const TargetAdvancerConfig& config, uint64_t span,
    const TargetSearch& search, uint64_t search_size, bool use_dex
){
    double advances_per_second = m_humanoids / m_recovery.clock.tick_seconds;
    m_first_press = soonest_press(m_recovery, m_humanoids, config.lead_seconds);
    //  The soonest press that leaves time for a try at lining up its target first.
    uint64_t first_align_press = m_first_press
        + (uint64_t)(LINE_UP_SECONDS * advances_per_second) + 1;

    uint64_t scan_from = m_first_press + span;
    std::vector<uint64_t> matches = search(m_recovery.state, scan_from, scan_from + search_size);

    //  The soonest target that can be reached.
    //  Whether a press can reach it only matters once no more Pokedex scrolls are planned.
    for (uint64_t advance : matches){
        if (advance < span || advance - span < m_first_press){
            continue;
        }
        uint64_t press = advance - span;
        //  Each tick advances once per humanoid, and a press falls between ticks.
        bool reachable = press % m_humanoids == 0 || press >= first_align_press
            || (use_dex && m_dex.plan(press - m_first_press, advances_per_second, dex_align_seconds(m_humanoids)).kind != DexPlan::Kind::None);
        if (reachable){
            m_target_advance = advance;
            m_press_advance = press;
            return true;
        }
    }
    m_failure = matches.empty()
        ? "no matching " + STRING_POKEMON + " within " + std::to_string(search_size) + " advances"
        : std::to_string(matches.size()) + " matching advance(s), but none a press can reach";
    return false;
}


bool TargetAdvancer::reach_target(
    SingleSwitchProgramEnvironment& env, ProControllerContext& context,
    const TargetAdvancerConfig& config, uint64_t span,
    const TargetSearch& search,
    const std::function<double()>& seconds_left,
    const std::function<void(uint64_t target_advance)>& show_target
){
    //  Pick the soonest matching target that is in range.
    //  Scroll the Pokedex to bring it closer, and determine the RNG state again.
    //  After the last scroll, if a press cannot reach it, line the RNG up with the target
    //  by using the registered item menu to add an offset to the RNG's advances.
    enum class Step{
        FindTarget,     //  pick the soonest target a press can reach
        CheckTarget,    //  check that the target can still be reached
        MoveCloser,     //  scroll the Pokedex toward the target, or check that a press can reach it
        LineUp,         //  reopen the registered item menu so a press can reach the target
    };

    uint8_t humanoids = m_humanoids;
    double advances_per_second = humanoids / m_recovery.clock.tick_seconds;
    const bool use_dex = config.dex_scrolling;

    size_t targets_picked = 0;
    Step step = m_have_target ? Step::CheckTarget : Step::FindTarget;
    while (true){
        switch (step){
        case Step::FindTarget:{
            if (targets_picked >= MAX_TARGETS_PICKED){
                m_failure = "none of the " + std::to_string(targets_picked) + " targets picked could be reached";
                return false;
            }
            targets_picked++;
            uint64_t search_size = config.max_target_advances;

            //  Only look as far as can be reached in the time left.
            //  Before the first trip is measured, how many advances each trip adds is unknown, so the search is not limited yet.
            double left = seconds_left ? seconds_left() : -1;
            if (left >= 0 && !(use_dex && !m_dex.measured())){
                uint64_t reachable = (uint64_t)(left * advances_per_second);
                if (use_dex){
                    reachable = std::max(reachable, m_dex.advances_within(left, advances_per_second));
                }
                search_size = std::min(search_size, reachable);
                if (search_size == 0){
                    m_failure = "there is too little time left to reach any target";
                    return false;
                }
            }
            if (!find_target(config, span, search, search_size, use_dex)){
                return false;
            }
            m_have_target = true;
            m_realigning = false;
            step = Step::MoveCloser;
            break;
        }

        case Step::CheckTarget:
            m_first_press = soonest_press(m_recovery, humanoids, config.lead_seconds);
            if (m_press_advance < m_first_press){
                env.log_info("Target advance " + std::to_string(m_target_advance)
                    + " can no longer be reached. Looking for another.", COLOR_ORANGE);
                m_have_target = false;
                step = Step::FindTarget;
                break;
            }
            step = Step::MoveCloser;
            break;

        case Step::MoveCloser:{
            m_wait_seconds = std::chrono::duration_cast<std::chrono::duration<double>>(
                m_recovery.clock.time_of_advance(m_press_advance) - current_time()
            ).count();
            if (show_target){
                show_target(m_target_advance);
            }

            uint64_t distance = m_press_advance - m_first_press;
            DexPlan plan;
            if (use_dex){
                plan = m_dex.plan(distance, advances_per_second, dex_align_seconds(humanoids));
            }
            if (plan.kind != DexPlan::Kind::None){
                env.log_info("Target advance " + std::to_string(m_target_advance) + " is "
                    + std::to_string(distance) + " advances away. " + describe_dex_trip(plan), COLOR_BLUE);
                if (!dex_trip(env, context, config, plan)){
                    return false;
                }
                step = m_have_target ? Step::CheckTarget : Step::FindTarget;
                break;
            }

            //  Each tick advances once per humanoid, and a press falls between ticks.
            if (m_press_advance % humanoids == 0){
                if (use_dex){
                    env.log_info("The target is too close to scroll the " + STRING_POKEDEX
                        + ", so waiting " + tostr_default(m_wait_seconds / 60)
                        + " minutes for it.", COLOR_BLUE);
                }
                return true;
            }
            //  If the state moved while waiting, try even with less time, since the target is lost without a try.
            double try_seconds = m_realigning ? 40 : LINE_UP_SECONDS;
            if ((double)distance / advances_per_second < try_seconds){
                env.log_info("A press cannot reach target advance " + std::to_string(m_target_advance)
                    + ", and it cannot be lined up in time. Looking for another.", COLOR_ORANGE);
                m_have_target = false;
                step = Step::FindTarget;
                break;
            }
            step = Step::LineUp;
            break;
        }

        case Step::LineUp:{
            size_t past = (size_t)(m_press_advance % humanoids);
            //  Each reopen adds one advance, which moves the ticks one advance later.
            //  A single reopen is reliable for adding one advance, but a few in a row are sometimes unreliable.
            //  So, if the state is within three advances of the target alignment,
            //  it's safer to get there one advance at a time to avoid overshooting.
            size_t reopens = past <= 3 ? 1 : past;
            env.log_info("A press cannot reach advance " + std::to_string(m_press_advance)
                + ". Reopening the menu " + std::to_string(reopens) + " time(s) to line it up.", COLOR_BLUE);
            TripResult trip = reopen_blinks_trip(
                env, context, m_eye_box, m_watchers, m_callbacks, m_collection_display,
                m_blink_config, reopens, m_recovery
            );
            if (!trip.success){
                m_failure = trip.failure_reason;
                return false;
            }
            if (!renumber(trip.new_base)){
                env.log_info("Reopening the registered item menu went past the target. Looking for another.", COLOR_ORANGE);
                m_have_target = false;
                step = Step::FindTarget;
                break;
            }
            step = Step::CheckTarget;
            break;
        }
        }
    }
}


bool TargetAdvancer::dex_trip(
    SingleSwitchProgramEnvironment& env, ProControllerContext& context,
    const TargetAdvancerConfig& config, DexPlan plan
){
    WallClock start = current_time();
    TripResult trip;
    if (plan.kind == DexPlan::Kind::Scroll){
        trip = dex_scroll_trip(
            env, context, m_eye_box, m_watchers, m_callbacks, m_collection_display,
            m_blink_config, plan.count, config.dex_pair_entry,
            m_dex.scroll_search_margin(plan.count), m_recovery
        );
        if (!trip.success){
            m_failure = trip.failure_reason;
            return false;
        }
        m_dex_on_first = true;
    }else{
        trip = dex_step_trip(
            env, context, m_eye_box, m_watchers, m_callbacks, m_collection_display,
            m_blink_config, plan.count, 500ms, m_dex_on_first,
            m_dex.step_search_margin(plan.count), m_recovery
        );
        if (!trip.success){
            m_failure = trip.failure_reason;
            return false;
        }
    }
    record_dex_trip(
        env.logger(), plan, trip.passes, trip.moves, trip.added, trip.seconds,
        std::chrono::duration<double>(current_time() - start).count()
    );
    if (!renumber(trip.new_base)){
        env.log_info("The " + STRING_POKEDEX + " went past the target. Looking for another.", COLOR_ORANGE);
        m_have_target = false;
    }
    return true;
}


bool TargetAdvancer::hold_for_press(
    SingleSwitchProgramEnvironment& env, ProControllerContext& context,
    const TargetAdvancerConfig& config
){
    HoldResult hold = hold_and_reanchor(
        env, context, m_watchers, m_callbacks, m_recovery, m_blink_config,
        m_press_advance, config.lead_seconds, m_state_display
    );
    if (hold.outcome == HoldOutcome::StateMoved){
        log_rng_state(env.logger(), m_recovery);
        m_realigning = true;
        if (!renumber(hold.new_base)){
            m_have_target = false;
        }
        return false;
    }
    m_clock_trusted = hold.outcome == HoldOutcome::Ready;
    if (!m_clock_trusted){
        env.log_warning("The clock could not be confirmed before this press.");
    }
    return true;
}


void TargetAdvancer::record_dex_trip(
    Logger& logger, const DexPlan& plan, size_t passes, size_t moves,
    int64_t added, double seconds, double trip_seconds
){
    if (plan.kind == DexPlan::Kind::Scroll){
        m_dex.record_scroll(logger, passes, moves, added, seconds);
        return;
    }
    //  Moving to the step pair adds an unknown amount, so such a trip can't be used as a measurement.
    //  The Pokedex keeps its place, so the next trip starts on the pair.
    if (moves > 0){
        return;
    }
    if (!m_dex.open_measured()){
        m_dex.record_open(logger, added, trip_seconds);
    }else if (!m_dex.steps_measured()){
        m_dex.record_steps(logger, plan.count, added, seconds);
    }
}


}
}
}
