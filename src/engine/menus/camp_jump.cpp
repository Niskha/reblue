/**
 * @file    engine/menus/camp_jump.cpp
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#include "engine/menus/camp_jump.h"

namespace bd::engine::camp {

bool OpeningLetsCampOpen(std::string_view stage, bool campKeyHeld) {
  return campKeyHeld && stage == kOpeningStage;
}

ShutKeys FieldKeysShut(std::string_view stage, uint32_t sceneFlags, int32_t cooldown, bool campInOpening) {
  ShutKeys shut;
  shut.map = (sceneFlags & kMenuLockBit) != 0 || cooldown > kCampCloseCooldown;
  shut.camp = shut.map && !(campInOpening && OpeningLetsCampOpen(stage, true));
  return shut;
}

int RowOf(std::span<const int> entryIds, Page page) {
  for (size_t row = 0; row < entryIds.size(); ++row) {
    if (entryIds[row] == static_cast<int>(page))
      return static_cast<int>(row);
  }
  return -1;
}

void Jump::Ask(Page page, double now) {
  target_ = page;
  pending_ = true;
  opened_ = false;
  since_ = now;
}

JumpStep Jump::TopEntered(const JumpView &view, bool listBuilt, double now) {
  if (!pending_ || !opened_ || !listBuilt)
    return JumpStep::Wait;
  if (now - since_ > kLapseSeconds || now < since_) {
    pending_ = false;
    return JumpStep::Wait;
  }
  pending_ = false;
  if (view.row < 0)
    return JumpStep::Wait;
  return view.rowEnabled ? JumpStep::Choose : JumpStep::Point;
}

JumpStep Jump::Tick(const JumpView &view, double now) {
  if (!pending_)
    return JumpStep::Wait;
  if (now - since_ > kLapseSeconds || now < since_) {
    pending_ = false;
    return JumpStep::Wait;
  }
  if (view.topFocused) {
    pending_ = false;
    if (view.row < 0)
      return JumpStep::Wait;
    return view.rowEnabled ? JumpStep::Choose : JumpStep::Point;
  }
  if (view.inField && !opened_) {
    opened_ = true;
    return JumpStep::OpenCamp;
  }
  return JumpStep::Wait;
}

}  // namespace bd::engine::camp
