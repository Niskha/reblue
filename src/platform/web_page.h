/**
 * @file    platform/web_page.h
 * @brief   The browser page's controls, reached from the game's own menus: fullscreen, reporting a
 *          problem, and whether debug information is sent; and the game's first frame, which ends
 *          the page's loading screen. Browser builds only; elsewhere Available() is false and the
 *          rest do nothing.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#pragma once

namespace bd::platform::web {

// Whether there is a page to talk to (a browser build).
bool Available();

// Whether the page is in fullscreen, as it last said (Module._bd_web_fullscreen_changed).
bool Fullscreen();

// Asks the page to enter or leave fullscreen (Module.reblueSetFullscreen). A browser grants
// fullscreen only shortly after a key press or a click, so a menu choice made with a keyboard or
// mouse works and one made with a gamepad is refused by the browser (the page says so).
void SetFullscreen(bool on);

// Opens the page's problem report (Module.reblueReportProblem): a comment, a screenshot and the
// recent log, sent only when the player says so.
void ReportProblem();

// Tells the page whether to send debug information (Module.reblueSetTelemetry), when the player
// changes the setting in the game's menu.
void TelemetryChanged(bool on);
// The display's refresh rate as the page measures it (Module._bd_web_display_rate), 60 until it
// says; 0 where there is no page. A browser paces nothing for the game, so its "Display rate" frame
// limit uses this (gpu/present.cpp).
int DisplayRate();

// Tells the page, the first time only, that the game has shown a frame (Module.reblueGameShown): its
// loading screen comes down. Cheap enough to call on every frame.
void FirstFrameShown();

}  // namespace bd::platform::web
