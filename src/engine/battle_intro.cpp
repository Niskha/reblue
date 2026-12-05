/**
 * @file    engine/battle_intro.cpp
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#include "engine/battle_intro.h"

#include <chrono>

#include "core/cvar_table.h"
#include "engine/battle_task.h"

namespace bd::engine {

namespace {

using Clock = std::chrono::steady_clock;

// Written and read on the game's thread: the battle update and the pad poll's hold-to-skip.
bool g_holdMaySkip = false;
bool g_requested = false;
Clock::time_point g_seen{};

}  // namespace

void TickBattleIntro(uint32_t battleAddress) {
  BattleTask battle(battleAddress);
  battle_intro::View view;
  view.playing = battle && battle.IntroPlaying();
  view.setting = cvars::Get().skip_battle_intros.Get();
  view.requested = g_requested;
  if (battle_intro::SkipNow(view))
    battle.SkipIntro();
  g_requested = false;
  g_holdMaySkip = battle_intro::HoldMaySkip(view);
  g_seen = Clock::now();
}

bool BattleIntroHoldMaySkip() {
  return g_holdMaySkip &&
         std::chrono::duration<double>(Clock::now() - g_seen).count() < battle_intro::kStaleSeconds;
}

void RequestBattleIntroSkip() {
  g_requested = true;
}

}  // namespace bd::engine
