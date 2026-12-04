/**
 * @file    core/bind_defaults.h
 * @brief   The pad buttons' key defaults, and the old ones browser profiles may still hold.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 *
 * Kept free of the SDK so it can be tested on its own (tests/reblue-web in the re:Blue Web
 * repository).
 */
#pragma once

#include <optional>
#include <string_view>

namespace bd::binds {

#if defined(__EMSCRIPTEN__)
inline constexpr bool kBrowser = true;
#else
inline constexpr bool kBrowser = false;
#endif

// The SDK's hid.keybind_* settings, as this game sets them at the title layer (reblue_app.cpp): the
// PC convention layout natively, and in browser builds the layout of the binding layer's own browser
// defaults (engine/input/actions.cpp: E or the left button is A, Tab is Y, Q and R the shoulders), so
// a key means the same button whichever layer reads it.
struct PadBindDefault {
  std::string_view setting;
  std::string_view browser;
  std::string_view native;
};

inline constexpr PadBindDefault kPadBindDefaults[] = {
    {"hid.keybind_a", "E,LMB", "LMB,Ctrl+Space"},
    {"hid.keybind_b", "RMB,Escape,Backspace", "RMB,Escape"},
    {"hid.keybind_x", "Space", "Space"},
    {"hid.keybind_y", "Tab", "C"},
    {"hid.keybind_left_trigger", "Z,MMB", "Z"},
    {"hid.keybind_right_trigger", "F", "F"},
    {"hid.keybind_left_shoulder", "Q", "E"},
    {"hid.keybind_right_shoulder", "R", "Q"},
    {"hid.keybind_back", "End", "Tab"},
    {"hid.keybind_lstick_up", "W", "W"},
    {"hid.keybind_lstick_down", "S", "S"},
    {"hid.keybind_lstick_left", "A", "A"},
    {"hid.keybind_lstick_right", "D", "D"},
    {"hid.keybind_lstick_press", "K", "K"},
    {"hid.keybind_rstick_press", "L", "L"},
    {"hid.keybind_start", "M", "M"},
};

// The setting's default in this build (browser or native), or nullopt for a setting not listed.
constexpr std::optional<std::string_view> DefaultOf(std::string_view setting, bool browser) {
  for (const PadBindDefault &d : kPadBindDefaults) {
    if (d.setting == setting)
      return browser ? d.browser : d.native;
  }
  return std::nullopt;
}

// Whether text is the setting's default in this build. A config file need not hold it: the SDK saves
// a setting whose text differs from its own compiled default, and these title-layer values all do,
// so each save wrote the layout of the day into the file, where it outranks every later default.
// That kept a browser profile on the native layout (A on Ctrl+Space) after the browser got its own.
constexpr bool IsDefault(std::string_view setting, std::string_view text, bool browser) {
  const std::optional<std::string_view> d = DefaultOf(setting, browser);
  return d.has_value() && *d == text;
}

// What a browser profile saved before 2026-12-03 may hold in place of the browser layout: browser
// builds set the native layout then, B apart (re:Blue 44fb878 gave them their own), and each save
// wrote it to the file. A fixed record of those builds, not today's native column: a value still
// exactly what they set is their default, not the player's choice, and gets today's browser default;
// any other value is kept.
struct StaleBind {
  std::string_view setting;
  std::string_view saved;
  std::string_view now;
};

inline constexpr StaleBind kBrowserLayoutBefore20261203[] = {
    {"hid.keybind_a", "LMB,Ctrl+Space", "E,LMB"},
    {"hid.keybind_y", "C", "Tab"},
    {"hid.keybind_left_trigger", "Z", "Z,MMB"},
    {"hid.keybind_left_shoulder", "E", "Q"},
    {"hid.keybind_right_shoulder", "Q", "R"},
    {"hid.keybind_back", "Tab", "End"},
};

// Today's browser default for a setting still holding what those builds set, or nullopt.
constexpr std::optional<std::string_view> BrowserReplacementFor(std::string_view setting, std::string_view saved) {
  for (const StaleBind &stale : kBrowserLayoutBefore20261203) {
    if (stale.setting == setting && stale.saved == saved)
      return stale.now;
  }
  return std::nullopt;
}

}  // namespace bd::binds
