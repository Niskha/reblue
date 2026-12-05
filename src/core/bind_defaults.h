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
  std::string_view pad; // the button's own input, as a bind.* value spells it
};

inline constexpr StaleBind kBrowserLayoutBefore20261203[] = {
    {"hid.keybind_a", "LMB,Ctrl+Space", "E,LMB", "PadA"},
    {"hid.keybind_y", "C", "Tab", "PadY"},
    {"hid.keybind_left_trigger", "Z", "Z,MMB", "PadLT"},
    {"hid.keybind_left_shoulder", "E", "Q", "PadLB"},
    {"hid.keybind_right_shoulder", "Q", "R", "PadRB"},
    {"hid.keybind_back", "Tab", "End", "PadBack"},
};

// Today's browser default for a setting still holding what those builds set, or nullopt.
constexpr std::optional<std::string_view> BrowserReplacementFor(std::string_view setting, std::string_view saved) {
  for (const StaleBind &stale : kBrowserLayoutBefore20261203) {
    if (stale.setting == setting && stale.saved == saved)
      return stale.now;
  }
  return std::nullopt;
}

namespace detail {

// A mouse, pad or stick input in a bind list ("Shift+LMB" counts by its input, LMB), as against a key.
constexpr bool NotAKey(std::string_view token) {
  const size_t plus = token.rfind('+');
  const std::string_view input = plus == std::string_view::npos ? token : token.substr(plus + 1);
  constexpr std::string_view kMouse[] = {"LMB", "RMB", "MMB", "Mouse4", "Mouse5",
                                         "WheelUp", "WheelDown", "WheelLeft", "WheelRight"};
  for (std::string_view mouse : kMouse) {
    if (input == mouse)
      return true;
  }
  return input.starts_with("Pad") || input.starts_with("LStick") || input.starts_with("RStick");
}

// Calls each comma-separated token of a list, spaces around it trimmed; false from the call stops.
template <typename F>
constexpr bool EachToken(std::string_view list, F &&each) {
  while (true) {
    const size_t comma = list.find(',');
    std::string_view token = list.substr(0, comma);
    while (!token.empty() && token.front() == ' ')
      token.remove_prefix(1);
    while (!token.empty() && token.back() == ' ')
      token.remove_suffix(1);
    if (!each(token))
      return false;
    if (comma == std::string_view::npos)
      return true;
    list.remove_prefix(comma + 1);
  }
}

// Whether list's keys (its tokens that NotAKey refuses, in order) are exactly keys's.
constexpr bool SameKeys(std::string_view list, std::string_view keys) {
  constexpr size_t kMax = 16;
  std::string_view want[kMax]{};
  size_t wanted = 0;
  const bool fits = EachToken(keys, [&](std::string_view token) {
    if (token.empty() || NotAKey(token))
      return true;
    if (wanted == kMax)
      return false;
    want[wanted++] = token;
    return true;
  });
  if (!fits || wanted == 0)
    return false;
  size_t seen = 0;
  const bool same = EachToken(list, [&](std::string_view token) {
    if (token.empty() || NotAKey(token))
      return true;
    if (seen == wanted || token != want[seen])
      return false;
    ++seen;
    return true;
  });
  return same && seen == wanted;
}

constexpr bool HasToken(std::string_view list, std::string_view wanted) {
  bool found = false;
  EachToken(list, [&](std::string_view token) {
    found = found || token == wanted;
    return !found;
  });
  return found;
}

}  // namespace detail

// The old button a binding layer entry (bind.<action>) was copied from, or null. The first time the
// binding layer read a profile, it seeded each action's entry from the hid.keybind_* setting of the
// action's pad button: that setting's keys, then the action's own mouse and pad inputs
// (Bindings::Migrate). From a profile those builds saved, A's actions got "Ctrl+Space,LMB,PadA", and
// replacing hid.keybind_a later left them so: the prompts showed Ctrl+Space and E did nothing (a
// player's report, 2026-12-05). An entry still binding that button's input, whose keys are exactly the
// old setting's keys in order, is that copy: it gets the action's default back. Any other entry was
// the player's, and is kept.
constexpr const StaleBind *SeededFromOldLayout(std::string_view bindValue) {
  for (const StaleBind &stale : kBrowserLayoutBefore20261203) {
    if (detail::HasToken(bindValue, stale.pad) && detail::SameKeys(bindValue, stale.saved))
      return &stale;
  }
  return nullptr;
}

}  // namespace bd::binds
