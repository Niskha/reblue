/**
 * @file    engine/menus/camp_jump.h
 * @brief   Keys straight to a camp page, and the camp menu in the opening: the decisions alone,
 *          free of the engine, so they test natively (camp_access.cpp acts on them).
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace bd::engine::camp {

// The camp's pages. The top menu lists only those the party can have (the opening's has no
// Shadow, Skill or Spells), so a page is found by the entry id its row carries: the camp state the
// page runs in, which the camp's update hands to its state change (0x822D9210) on a confirm. Read
// from the lists in Fresco Villa (2 to 9, 11, 12) and the opening (2, 5, 6, 8, 9, 11, 12); neither
// lists a 10.
enum class Page : int {
  Status = 2,
  Shadow = 3,
  Skill = 4,
  Accessories = 5,
  Heal = 6,
  Spells = 7,
  Items = 8,
  Formation = 9,
  Settings = 11,
  Save = 12,
};

// The row whose entry id is the page's, -1 when the menu doesn't list it.
int RowOf(std::span<const int> entryIds, Page page);

// The opening's stage: Talta, where a new game starts once its credits end. Its script keeps the
// camp shut with what the camp key's check in ScriptManTask__Update reads besides the player's
// state: bit 0 of the scene task's flag word, which the script sets on a new game, and a cooldown
// that bdScriptPostExecute renews to 30 on every pass while the scene's script runs (all that
// shuts it after a save made there is loaded: the bit is clear then).
inline constexpr std::string_view kOpeningStage = "bg41_01";
inline constexpr uint32_t kMenuLockBit = 0x1;

// Whether the camp key's check lets the camp open past those two: in the opening only, and only
// while the camp key is held, so the map key (the same check's other button) stays shut there.
// Everything else the check refuses for still stands.
bool OpeningLetsCampOpen(std::string_view stage, bool campKeyHeld);

// The cooldown the camp leaves as it closes, which runs out in as many frames; more is a script's.
inline constexpr int32_t kCampCloseCooldown = 5;

// Which of the field's camp and map keys the game keeps shut now, so the page's hints leave them
// out: the lock bit or a script's cooldown shuts both, except the camp in the opening where
// campInOpening lets it through (browser builds).
struct ShutKeys {
  bool camp = false;
  bool map = false;
};
ShutKeys FieldKeysShut(std::string_view stage, uint32_t sceneFlags, int32_t cooldown, bool campInOpening);

// What the camp's state lets a jump do this frame.
struct JumpView {
  bool inField = false;     // field play has the input: the camp key would open the camp
  bool topFocused = false;  // the camp's top menu is up and takes the cursor and a confirm
  int row = -1;             // its row for the wanted page, -1 when it doesn't list the page
  bool rowEnabled = false;  // that row can be chosen (a greyed one can't)
};

enum class JumpStep {
  Wait,      // nothing to do this frame
  OpenCamp,  // press the camp key
  Choose,    // put the cursor on the row and confirm it
  Point,     // put the cursor on the row only: it can't be chosen now
};

// The camp's states (its task's +0x6C, set by its state change, 0x822D9210): 0 while it is built,
// the opening transition (written directly, not through the state change), the top menu, and a
// page's state, its entry id (Page). Built, the camp enters the top state at once, then the
// opening transition, then the top state again as the top menu takes over; a page is entered
// straight from the top state; Back goes through the transition and 18 to the top state.
inline constexpr int kBuildingState = 0;
inline constexpr int kTopState = 1;
inline constexpr int kTransitionState = 14;

// One jump to a page: the camp key first if the field has the input, then the page. A camp the
// jump opened goes on to the page in the same update its opening transition ends and puts up the
// top menu (TopEntered), with the top screen hidden meanwhile, so it never shows; a camp already
// on its top menu gets the row chosen once it takes input (Tick). A jump the camp never answers
// (the game refused the camp) lapses.
class Jump {
public:
  static constexpr double kLapseSeconds = 1.5;

  void Ask(Page page, double now);
  JumpStep Tick(const JumpView &view, double now);
  // The camp just entered its top menu state. listBuilt: its list holds its rows already (when it
  // doesn't, Tick chooses the row once the menu takes input, as for a camp opened by hand). Choose
  // means: go straight to the page's state; Point: leave the cursor on its greyed row.
  JumpStep TopEntered(const JumpView &view, bool listBuilt, double now);

  bool Pending() const { return pending_; }
  // A jump that opened the camp itself is under way: the camp's top screen stays hidden for it.
  bool OpenedCamp() const { return pending_ && opened_; }
  Page Target() const { return target_; }

private:
  Page target_ = Page::Status;
  bool pending_ = false;
  bool opened_ = false;
  double since_ = 0.0;
};

}  // namespace bd::engine::camp
