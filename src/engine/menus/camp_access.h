/**
 * @file    engine/menus/camp_access.h
 * @brief   Keys straight to a camp page (Action::OpenSkills, OpenItems, OpenSettings, OpenStatus,
 *          OpenAccessories), and the camp menu in the opening, which the game keeps shut there
 *          (browser builds).
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#pragma once

#include <rex/types.h>

namespace bd::engine {

// Whether the camp key's check in the scene task's update may pass the opening's lock bit and
// cooldown (camp_jump.h): browser builds, in the opening, while the camp key is held.
bool CampOpeningLetsCampOpen();

// Once per pad poll, after the actions resolve (pad_writer.cpp), on the game's thread: starts a
// jump on a page key and moves it along.
void TickCampAccess();

// The camp (its task at campAddress) just entered its top menu state: a page key's jump that
// opened it goes on to the page now (bdCampMainTaskSetState's hook).
void CampTopEntered(u32 campAddress);

}  // namespace bd::engine
