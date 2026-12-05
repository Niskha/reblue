/**
 * @file    engine/battle_intro.h
 * @brief   A battle's opening camera sweep, skipped at once (bd.skip_battle_intros) or by holding A
 *          (engine/input/input_hints.cpp), through the game's own way out of it
 *          (BattleTask::SkipIntro).
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#pragma once

#include <cstdint>

namespace bd::engine {

namespace battle_intro {

// What the battle's update shows this frame, and what's asked of it.
struct View {
  bool playing = false;   // the opening runs (phase 0, sub-phase 1)
  bool setting = false;   // bd.skip_battle_intros
  bool requested = false; // a hold of A asked for the skip
};

// Whether to end the opening now: the setting skips every one, a request skips this one.
constexpr bool SkipNow(const View &view) {
  return view.playing && (view.setting || view.requested);
}

// Whether a hold may skip it (the page's "Hold: Skip"): it plays and nothing ends it this frame.
constexpr bool HoldMaySkip(const View &view) {
  return view.playing && !SkipNow(view);
}

// How long a published "the opening plays" holds without a battle update to renew it: a battle
// that ends mid-opening (an escape, a scripted end) leaves no stale hint.
inline constexpr double kStaleSeconds = 0.5;

}  // namespace battle_intro

// The battle scene's update, before it runs (battle_task.cpp's hook), on the game's thread: ends
// the opening when the setting or a hold asks, and publishes whether it plays.
void TickBattleIntro(uint32_t battleAddress);

// Whether a battle's opening plays and a hold of A may skip it, as of the battle's last update.
bool BattleIntroHoldMaySkip();

// Asks the next battle update to end the opening (a hold of A completed).
void RequestBattleIntroSkip();

}  // namespace bd::engine
