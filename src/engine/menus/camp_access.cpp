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
REX_IMPORT(__imp__bdCampMainTaskSetState, CampMainTaskSetState, void(u32, u32));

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
// C the class page (Skill, where a shadow's class is set), I the items, O the settings, P the
// party's status, K the accessories.
constexpr PageKey kPageKeys[] = {
    {Action::OpenSkills, camp::Page::Skill},
    {Action::OpenItems, camp::Page::Items},
    {Action::OpenSettings, camp::Page::Settings},
    {Action::OpenStatus, camp::Page::Status},
    {Action::OpenAccessories, camp::Page::Accessories},
};

// More than the camp lists (ten pages), so a list that grew still finds its pages.
constexpr size_t kMaxRows = 16;

// The camp's layouts for its top screen: slot 0 the opening transition's (the top list and the
// party sliding in), slot 2 the top menu (CampMainTask::TopMenu). Slot 1, the band with the gold,
// time and place, stays on every page. The opening transition lasts until slot 0's animation
// ends, so hiding the layout from the start kept the camp in it for good (tried); hidden once its
// animation is at the end, the transition still ends. The camp hides slot 0 itself as it enters
// its top state, and shows slot 2 there, Back included.
constexpr size_t kOpeningSlot = 0;

// A jump's camp skips the opening transition without drawing it: its animation is put at its end
// and the layout hidden, so the camp goes on to its top state, and the page, at its next update.
void FinishOpening(const CampMainTask &camp) {
  if (static_cast<int>(camp.State()) != camp::kTransitionState)
    return;
  D2AnimeTask opening = camp.Layout(kOpeningSlot);
  if (opening && opening.AnimLength() > 0.0f) {
    opening.SetAnimTime(opening.AnimLength());
    opening.SetVisible(false);
  }
}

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

// The page's row in the camp's top list, with whether it can be chosen.
void FindRow(const AnimeMenu &list, camp::Page page, camp::JumpView &view) {
  std::array<int, kMaxRows> ids{};
  const int rows = std::min(list.EntryCount(), static_cast<int>(kMaxRows));
  for (int i = 0; i < rows; ++i)
    ids[size_t(i)] = list.EntryId(i);
  view.row = camp::RowOf(std::span<const int>(ids.data(), size_t(rows)), page);
  view.rowEnabled = view.row >= 0 && list.EntryEnabled(view.row);
}

// The camp's top list while it's on screen, null otherwise.
AnimeMenu TopList() {
  const CampMainTask camp = CampMainTask::Get();
  if (!camp || !camp.TopMenu().IsVisible())
    return {};
  return camp.TopList();
}

}  // namespace

bool CampOpeningLetsCampOpen() {
  if (!kCampInOpening || !InputActions::Get().Held(Action::MainMenu))
    return false;
  const ScriptManTask scene = Game::Get().ScriptManTask();
  return scene && camp::OpeningLetsCampOpen(scene.Script().Name(), true);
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
  if (g_jump.OpenedCamp()) {
    if (const CampMainTask camp = CampMainTask::Get())
      FinishOpening(camp);
  }

  const InputOwner owner = MenuMouse::Get().Owner();
  const AnimeMenu list = owner == InputOwner::CampTop ? TopList() : AnimeMenu{};
  camp::JumpView view;
  view.inField = owner == InputOwner::Field && Game::Get().FieldGameplayActive();
  view.topFocused = list && list.HasFocus();
  if (view.topFocused)
    FindRow(list, g_jump.Target(), view);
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

void CampTopEntered(u32 campAddress) {
  if (!g_jump.Pending())
    return;
  const AnimeMenu list = CampMainTask(campAddress).TopList();
  camp::JumpView view;
  const bool built = list && list.EntryCount() > 0;
  if (built)
    FindRow(list, g_jump.Target(), view);
  switch (g_jump.TopEntered(view, built, Now())) {
  case camp::JumpStep::Choose:
    // The cursor on the page's row, so Back returns to it, then the page's state as a confirm
    // would set it, before the top menu draws once.
    CampMenuSetSelectedIndex(list.Address(), u32(view.row), kScrollToShow);
    CampMainTaskSetState(campAddress, u32(static_cast<int>(g_jump.Target())));
    // The top menu would slide out over the page as it does after a confirm; the camp shows it
    // again as it enters its top state, Back included.
    CampMainTask(campAddress).TopMenu().SetVisible(false);
    break;
  case camp::JumpStep::Point:
    CampMenuSetSelectedIndex(list.Address(), u32(view.row), kScrollToShow);
    break;
  default:
    break;
  }
}

}  // namespace bd::engine

// The camp's state change (0x822D9210, camp state at +0x6C): a page key's jump goes on from the
// top menu to its page in the call that ends the opening transition and puts the top menu up
// (camp_jump.h, Jump::TopEntered). Not in the camp's first call, made while it is built: the
// build goes on to write the opening transition's state over the page's. The page is entered as a
// confirm enters it, the state change building it on leaving the top state.
void bdCampMainTaskSetState_hook(u32 camp, u32 state) {
  const int previous = static_cast<int>(bd::engine::CampMainTask(camp).State());
  CampMainTaskSetState(camp, state);
  if (static_cast<int>(state) == bd::engine::camp::kTopState && previous != bd::engine::camp::kBuildingState)
    bd::engine::CampTopEntered(camp);
}
REX_HOOK(bdCampMainTaskSetState, bdCampMainTaskSetState_hook);

// The camp key's check in ScriptManTask__Update (the scene task's update), at its two refusals the
// opening's script holds: the lock bit of the flag word just loaded into r11, then the cooldown
// loaded into r11 a few tests later (camp_jump.h). Everything else the check tests still applies:
// the player standing free, no event, no message, the camp and map tasks idle. The stage's name is
// only built when one of the two would refuse.
REX_MIDASM_HOOK(bdCampOpeningLock, (PPCRegister & flags)) {
  if ((flags.u32 & bd::engine::camp::kMenuLockBit) != 0 && bd::engine::CampOpeningLetsCampOpen())
    flags.u64 &= ~u64(bd::engine::camp::kMenuLockBit);
}
REX_MIDASM_AT(bdCampOpeningLock, 0x8219F088, before, r11);

REX_MIDASM_HOOK(bdCampOpeningCooldown, (PPCRegister & cooldown)) {
  if (cooldown.s32 > 0 && bd::engine::CampOpeningLetsCampOpen())
    cooldown.u64 = 0;
}
REX_MIDASM_AT(bdCampOpeningCooldown, 0x8219F164, before, r11);

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>

// The field's keys the game keeps shut, for the page's hints (page.js): bit 0 the camp key, bit 1
// the map key. An atomic only: the page calls this on the browser's main thread.
extern "C" EMSCRIPTEN_KEEPALIVE int bd_web_field_shut() {
  return bd::engine::g_shut.load(std::memory_order_relaxed);
}
#endif
