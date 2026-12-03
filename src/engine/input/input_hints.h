/**
 * @file    engine/input/input_hints.h
 * @brief   Hold A to skip a scene, and what the browser page's control hints show.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#pragma once

#include "engine/input/actions.h"

namespace bd::engine {

// How long A is held in a cutscene before the scene is skipped (as START skips it). A tap still
// does what A does there; a cutscene's dialogue has its own owner (MessWin), where A only advances.
inline constexpr double kHoldToSkipSeconds = 0.8;

// The opening (a new game's credits over Talta), which START doesn't skip.
inline constexpr i32 kOpeningEventId = 40000;  // event 400, scene 0

// The actions the page's hints name, in the order of the page's exports.
inline constexpr Action kHintActions[] = {
    Action::Confirm, Action::Cancel,   Action::Interact,  Action::Attack,
    Action::MainMenu, Action::WorldMap, Action::SkipScene, Action::SwitchSide,
};
inline constexpr int kHintActionCount = static_cast<int>(sizeof(kHintActions) / sizeof(kHintActions[0]));

// A name for each input owner, for the page (and logs).
const char *ToString(InputOwner owner);

// Once per pad poll, after the actions resolve (pad_writer.cpp): hold to skip, in browser builds,
// and the keys and state the page reads for its hints. Cheap when nothing changed.
void TickInputHints();

}  // namespace bd::engine
