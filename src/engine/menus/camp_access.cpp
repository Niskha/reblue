/**
 * @file    engine/menus/camp_access.cpp
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#include "engine/menus/camp_access.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <span>

#include <rex/ppc/hook.h>
#include <rex/ppc/midasm.h>
#include <rex/types.h>

#include "engine/d2anime/anime_menu.h"
#include "engine/d2anime/anime_mouse.h"
#include "engine/game.h"
#include "engine/input/action_state.h"
#include "engine/menus/camp_jump.h"
#include "engine/menus/camp_main_task.h"
#include "reblue_init.h"

REX_IMPORT(__imp__AnimeMenu_setSelectedIndex, CampMenuSetSelectedIndex, u32(u32, u32, u32));

namespace bd::engine {

namespace {

// AnimeMenu_setSelectedIndex's scrollMode that pulls the index into view, as hover uses.
constexpr u32 kScrollToShow = 1;

#if defined(__EMSCRIPTEN__)
constexpr bool kCampInOpening = true;
#else
constexpr bool kCampInOpening = false;  // native builds keep the game's own rule
#endif

struct PageKey {
  Action action;
  camp::Page page;
};
// C the class page (Skill, where a shadow's class is set), I the items, O the settings.
constexpr PageKey kPageKeys[] = {
    {Action::OpenSkills, camp::Page::Skill},
    {Action::OpenItems, camp::Page::Items},
    {Action::OpenSettings, camp::Page::Settings},
};

// More than the camp lists (ten pages), so a list that grew still finds its pages.
constexpr size_t kMaxRows = 16;

camp::Jump g_jump;

// The field's keys the game keeps shut (camp_jump.h), for the page's hints: bit 0 the camp key,
// bit 1 the map key. Written on the game's thread, read on the page's.
std::atomic<int> g_shut{0};

void PublishShut() {
  const Game &game = Game::Get();
  const ScriptManTask scene = game.ScriptManTask();
  if (!scene || !game.FieldGameplayActive()) {
    g_shut.store(0, std::memory_order_relaxed);
    return;
  }
  const u32 flags = scene.MenuFlags();
  const i32 cooldown = scene.MenuCooldown();
  // The stage's name only matters, and is only built, while something is shut.
  const bool locked = (flags & camp::kMenuLockBit) != 0 || cooldown > camp::kCampCloseCooldown;
  const camp::ShutKeys shut =
      locked ? camp::FieldKeysShut(scene.Script().Name(), flags, cooldown, kCampInOpening) : camp::ShutKeys{};
  g_shut.store((shut.camp ? 1 : 0) | (shut.map ? 2 : 0), std::memory_order_relaxed);
}

double Now() {
  using Clock = std::chrono::steady_clock;
  return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
}

// The camp's top list while it's on screen, null otherwise.
AnimeMenu TopList() {
  const CampMainTask camp = CampMainTask::Get();
  if (!camp || !camp.TopMenu().IsVisible())
    return {};
  return camp.TopList();
}

}  // namespace

bool CampOpeningLetsCampOpen(u32 sceneFlags) {
  if (!kCampInOpening || (sceneFlags & camp::kMenuLockBit) == 0 ||
      !InputActions::Get().Held(Action::MainMenu))
    return false;
  const ScriptManTask scene = Game::Get().ScriptManTask();
  return scene && camp::OpeningLetsCampOpen(scene.Script().Name(), sceneFlags, true);
}

void TickCampAccess() {
  PublishShut();
  const double now = Now();
  const InputActions &actions = InputActions::Get();
  for (const PageKey &key : kPageKeys) {
    if (actions.Pressed(key.action))
      g_jump.Ask(key.page, now);
  }
  if (!g_jump.Pending())
    return;

  const InputOwner owner = MenuMouse::Get().Owner();
  const AnimeMenu list = owner == InputOwner::CampTop ? TopList() : AnimeMenu{};
  camp::JumpView view;
  view.inField = owner == InputOwner::Field && Game::Get().FieldGameplayActive();
  view.topFocused = list && list.HasFocus();
  if (view.topFocused) {
    std::array<int, kMaxRows> ids{};
    const int rows = std::min(list.EntryCount(), static_cast<int>(kMaxRows));
    for (int i = 0; i < rows; ++i)
      ids[size_t(i)] = list.EntryId(i);
    view.row = camp::RowOf(std::span<const int>(ids.data(), size_t(rows)), g_jump.Target());
    view.rowEnabled = view.row >= 0 && list.EntryEnabled(view.row);
  }
  const int row = view.row;

  switch (g_jump.Tick(view, now)) {
  case camp::JumpStep::Wait:
    break;
  case camp::JumpStep::OpenCamp:
    InputActions::Get().Force(Action::MainMenu);
    break;
  case camp::JumpStep::Choose:
    CampMenuSetSelectedIndex(list.Address(), u32(row), kScrollToShow);
    InputActions::Get().Force(Action::Confirm);
    break;
  case camp::JumpStep::Point:
    CampMenuSetSelectedIndex(list.Address(), u32(row), kScrollToShow);
    break;
  }
}

}  // namespace bd::engine

// The camp key's check in ScriptManTask__Update (the scene task's update), at its two refusals the
// opening's script holds: the lock bit of the flag word just loaded into r11, then the cooldown
// loaded into r11 a few tests later (camp_jump.h). Everything else the check tests still applies:
// the player standing free, no event, no message, the camp and map tasks idle.
REX_MIDASM_HOOK(bdCampOpeningLock, (PPCRegister & flags)) {
  if (bd::engine::CampOpeningLetsCampOpen(flags.u32))
    flags.u64 &= ~u64(bd::engine::camp::kMenuLockBit);
}
REX_MIDASM_AT(bdCampOpeningLock, 0x8219F088, before, r11);

REX_MIDASM_HOOK(bdCampOpeningCooldown, (PPCRegister & cooldown, PPCRegister & scene)) {
  if (bd::engine::CampOpeningLetsCampOpen(bd::engine::ScriptManTask(scene.u32).MenuFlags()))
    cooldown.u64 = 0;
}
REX_MIDASM_AT(bdCampOpeningCooldown, 0x8219F164, before, r11, r31);

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>

// The field's keys the game keeps shut, for the page's hints (page.js): bit 0 the camp key, bit 1
// the map key. An atomic only: the page calls this on the browser's main thread.
extern "C" EMSCRIPTEN_KEEPALIVE int bd_web_field_shut() {
  return bd::engine::g_shut.load(std::memory_order_relaxed);
}
#endif
