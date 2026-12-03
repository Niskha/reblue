/**
 * @file    engine/menus/camp_access.h
 * @brief   Keys straight to a camp page (Action::OpenSkills, OpenItems, OpenSettings), and the
 *          camp menu in the opening, which the game keeps shut there (browser builds).
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#pragma once

#include <rex/types.h>

namespace bd::engine {

// Whether the camp key's check in the scene task's update may pass the opening's lock, given the
// scene task's flag word (camp_jump.h): browser builds, while the camp key is held.
bool CampOpeningLetsCampOpen(u32 sceneFlags);

// Once per pad poll, after the actions resolve (pad_writer.cpp), on the game's thread: starts a
// jump on a page key and moves it along.
void TickCampAccess();

}  // namespace bd::engine
