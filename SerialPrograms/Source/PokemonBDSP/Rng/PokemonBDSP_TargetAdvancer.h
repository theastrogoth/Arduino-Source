/*  BDSP Target Advancer
 *
 *  From: https://github.com/PokemonAutomation/
 *
 *  For the programs that aim presses in the overworld:
 *  find the RNG state from the player's blinks, pick a wanted advance, bring it within reach,
 *  and wait until it is time to leave for the press.
 *
 */

#ifndef PokemonAutomation_PokemonBDSP_TargetAdvancer_H
#define PokemonAutomation_PokemonBDSP_TargetAdvancer_H

#include <stddef.h>
#include <stdint.h>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "CommonFramework/ImageTools/ImageBoxes.h"
#include "NintendoSwitch/NintendoSwitch_SingleSwitchProgram.h"
#include "Pokemon/Pokemon_Xorshift128.h"
#include "PokemonBDSP/Inference/Rng/PokemonBDSP_EyeCapture.h"
#include "PokemonBDSP_BlinkRecovery.h"
#include "PokemonBDSP_BoxDrawing.h"
#include "PokemonBDSP_DexTrips.h"
#include "PokemonBDSP_RngDisplays.h"
#include "PokemonBDSP_RngTools.h"

namespace PokemonAutomation{
namespace NintendoSwitch{
namespace PokemonBDSP{


struct TargetAdvancerConfig{
    //  How many characters blink.
    //  0 finds the number from the blinks, up to "max_auto_humanoids".
    uint8_t humanoids = 0;
    uint8_t max_auto_humanoids = 20;

    //  Time from leaving the blinks to the press.
    double lead_seconds = 10;

    //  How far ahead to look for a target.
    uint64_t max_target_advances = 1000000;

    //  Whether to use the Pokedex to reach far targets.
    bool dex_scrolling = false;
    //  Where in the Pokedex list the upper of two seen entries next to each other is,
    //  counted from 1 at the top.
    //  The cursor is stepped between them.
    //  It must be on this entry when the program starts.
    size_t dex_pair_entry = 1;
};

//  The wanted advances from "from" to "to", soonest first.
//  Advances are counted from "state".
using TargetSearch = std::function<std::vector<uint64_t>(
    const Pokemon::Xorshift128State& state, uint64_t from, uint64_t to
)>;

//  A search can stop after this many matches.
//  The soonest one a press can reach is well within them.
//  Without a limit, a filter that nearly everything passes can use gigabytes of memory.
const size_t MAX_TARGET_MATCHES = 100000;

//  The soonest advance a press can be on, leaving "lead_seconds" to get to it.
uint64_t soonest_press(const BlinkRecovery& recovery, uint8_t humanoids, double lead_seconds);


class TargetAdvancer{
public:
    TargetAdvancer(BlinkCollectionDisplay& collection_display, RngStateDisplay& state_display);

    //  Forget what earlier attempts learned: the number of characters that blink,
    //  what Pokedex trips added, and that the eye box was drawn.
    //  Call at the start of each run.
    void reset_run();

    //  Forget the eye watchers, the state and the target. Call at the start of each attempt.
    void reset_attempt();

    //  The game was reset, so the Pokedex cursor is back on the saved entry.
    //  Call after each game reset.
    void game_reloaded();

    //  Other characters' eyes to watch with the player's, for more blinks.
    //  Their slots in the tick are found from the blinks the first time, then kept for the run.
    //  The humanoid count must be set in TargetAdvancerConfig.
    void set_other_eyes(std::vector<BdspEyeTemplate> eyes);

    //  In the overworld, start watching the player's eye, and any eyes from set_other_eyes().
    //  "draw_box", if set, runs once the dialogue box is up
    //  and returns the box to use instead of "eye_box".
    //  "minimum_steadiness" is how alike the eye must look from one check to the next
    //  before it is watched.
    //  Lower it where something moves near the eye.
    bool watch_player_eye(
        SingleSwitchProgramEnvironment& env, ProControllerContext& context,
        const ImageFloatBox& eye_box, const std::function<ImageFloatBox()>& draw_box,
        double minimum_steadiness = BlinkSceneConfig().minimum_steadiness
    );
    //  The same, from a program's eye box options.
    //  If "draw" is set, the user is asked to draw the box the first time in a run.
    bool watch_player_eye(
        SingleSwitchProgramEnvironment& env, ProControllerContext& context,
        BoxOption& eye_box, bool draw, BoxConfirmButton& use_box,
        double minimum_steadiness = BlinkSceneConfig().minimum_steadiness
    );

    //  Find the state from the blinks.
    bool solve_state(
        SingleSwitchProgramEnvironment& env, ProControllerContext& context,
        const TargetAdvancerConfig& config
    );

    //  Start an attempt: reset_attempt(), then watch the player's eye and solve the state.
    bool start_attempt(
        SingleSwitchProgramEnvironment& env, ProControllerContext& context,
        const ImageFloatBox& eye_box, const TargetAdvancerConfig& config
    );
    //  The same, from a program's eye box options.
    bool start_attempt(
        SingleSwitchProgramEnvironment& env, ProControllerContext& context,
        BoxOption& eye_box, bool draw, BoxConfirmButton& use_box, const TargetAdvancerConfig& config,
        double minimum_steadiness = BlinkSceneConfig().minimum_steadiness
    );
    //  The same where the player holds still without the registered item menu.
    //  "scene" waits for that, and "scene_name" is for the log.
    bool start_attempt(
        SingleSwitchProgramEnvironment& env, ProControllerContext& context,
        BoxOption& eye_box, bool draw, BoxConfirmButton& use_box, const TargetAdvancerConfig& config,
        const BlinkSceneConfig& scene, const std::string& scene_name
    );

    //  After the press, with the player moved and the blinks left,
    //  find the state again from a few blinks instead of from scratch.
    //  It is looked for from the press
    //  up to "margin" advances past where the blinks alone would put it.
    //  False if it was not found, and then solve_state() can still find it from scratch.
    bool find_state_after_press(
        SingleSwitchProgramEnvironment& env, ProControllerContext& context,
        uint64_t margin
    );

    //  The same, when the press leaves a dialogue box up that must stay open,
    //  such as "Landed a Pokemon!" after fishing.
    //  Nothing is pressed.
    bool find_state_in_dialog(
        SingleSwitchProgramEnvironment& env, ProControllerContext& context,
        uint64_t margin
    );

    //  Pick the soonest wanted advance a press can reach,
    //  and bring it within reach: scroll the Pokedex toward it, or line the press up with a tick.
    //  "span" is the number of advances from the press to the advance "search" looks at.
    //  "seconds_left", if set, is how long there is to press, or -1 for no limit.
    //  "show_target" is told each target that is picked or renumbered.
    bool reach_target(
        SingleSwitchProgramEnvironment& env, ProControllerContext& context,
        const TargetAdvancerConfig& config, uint64_t span,
        const TargetSearch& search,
        const std::function<double()>& seconds_left,
        const std::function<void(uint64_t target_advance)>& show_target
    );

    //  Wait until it is time to leave for the press.
    //  Returns false if the state moved meanwhile, which means calling reach_target() again.
    bool hold_for_press(
        SingleSwitchProgramEnvironment& env, ProControllerContext& context,
        const TargetAdvancerConfig& config
    );

    //  Stop watching the eye, such as when a menu is about to cover it.
    void stop_watching();

    const BlinkRecovery& recovery() const{ return m_recovery; }
    uint8_t humanoids() const{ return m_humanoids; }

    uint64_t target_advance() const{ return m_target_advance; }
    uint64_t press_advance() const{ return m_press_advance; }
    //  When the press is due.
    WallClock press_time() const{ return m_recovery.clock.press_time(m_press_advance); }
    //  Seconds from when the target was last checked to the press.
    double wait_seconds() const{ return m_wait_seconds; }
    //  False if the clock could not be confirmed just before leaving for the press.
    bool clock_trusted() const{ return m_clock_trusted; }

    //  Why the last step failed.
    const std::string& failure() const{ return m_failure; }

private:
    //  Ask the user to draw the eye box.
    void draw_eye_box(
        SingleSwitchProgramEnvironment& env, ProControllerContext& context,
        BoxOption& eye_box, BoxConfirmButton& use_box
    );

    //  Both versions of finding the state after a press. "watch" starts the eye watchers.
    bool find_state_from_press(
        SingleSwitchProgramEnvironment& env, ProControllerContext& context,
        uint64_t margin, const std::function<bool()>& watch
    );

    bool find_target(
        const TargetAdvancerConfig& config, uint64_t span,
        const TargetSearch& search, uint64_t search_size, bool use_dex
    );

    //  Forget the target, and where the press would be.
    void forget_target();

    //  After the state is renumbered, update the shown advances,
    //  and count the target in the new numbering.
    //  False if it was passed.
    bool renumber(uint64_t new_base);

    //  Make a Pokedex trip, and measure it if that kind of trip has not been measured yet.
    //  A step trip with no steps measures opening and closing alone.
    bool dex_trip(
        SingleSwitchProgramEnvironment& env, ProControllerContext& context,
        const TargetAdvancerConfig& config, DexPlan plan
    );
    //  Add what a trip did to what is known about trips.
    //  "trip_seconds" is the whole trip, from leaving the blinks to finding the state again.
    void record_dex_trip(
        Logger& logger, const DexPlan& plan, size_t passes, size_t moves,
        int64_t added, double seconds, double trip_seconds
    );

private:
    BlinkCollectionDisplay& m_collection_display;
    RngStateDisplay& m_state_display;

    //  Kept for the whole run.
    uint8_t m_humanoids_found = 0;  //  0 until a state has been solved
    DexHistory m_dex;
    std::vector<BdspEyeTemplate> m_other_eyes;
    std::vector<uint8_t> m_slots_found;     //  each eye's slot, once found with other eyes
    bool m_dex_on_first = true;     //  the cursor is on the upper entry of the step pair

    //  Kept for one attempt.
    ImageFloatBox m_eye_box;
    bool m_eye_box_drawn = false;
    std::vector<std::unique_ptr<EyeBlinkWatcher>> m_watchers;
    std::vector<PeriodicInferenceCallback> m_callbacks;

    BlinkRecoveryConfig m_blink_config;
    BlinkRecovery m_recovery;
    uint8_t m_humanoids = 1;

    uint64_t m_first_press = 0;     //  the soonest advance a press can be on
    uint64_t m_target_advance = 0;
    uint64_t m_press_advance = 0;
    double m_wait_seconds = 0;
    bool m_have_target = false;
    bool m_realigning = false;      //  the state moved while waiting for this target
    bool m_clock_trusted = true;

    std::string m_failure;
};


}
}
}
#endif
