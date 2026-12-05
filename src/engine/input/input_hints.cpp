/**
 * @file    engine/input/input_hints.cpp
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#include "engine/input/input_hints.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <vector>

#include <rex/input_keys.h>
#include <rex/types.h>

#include "core/cvar_table.h"
#include "engine/battle_intro.h"
#include "engine/d2anime/anime_mouse.h"
#include "engine/game.h"
#include "engine/iss_event.h"
#include "engine/input/action_state.h"
#include "engine/input/binding_registry.h"
#include "engine/menus/settings_model.h"
#include "engine/sofdec_player.h"

namespace bd::engine {

const char *ToString(InputOwner owner) {
  static constexpr const char *kNames[] = {
      "Field",       "Menu",       "CampTop",     "Encounter",   "BattleTarget", "Battle",
      "Map",         "Event",      "Minigame",    "Mechat",      "ConfigBinds",  "ConfigMods",
      "ConfigDLC",   "ConfigLanguages", "Config", "ScriptWindow", "MessWin",     "Capture",
  };
  static_assert(sizeof(kNames) / sizeof(kNames[0]) == static_cast<size_t>(InputOwner::Count));
  const auto i = static_cast<size_t>(owner);
  return i < static_cast<size_t>(InputOwner::Count) ? kNames[i] : "?";
}

namespace {

// The keys, as keycaps read, the page shows for kHintActions: written on the input thread when the
// bindings change, read by the page on the browser's main thread, which must take no lock. A
// sequence count, odd while a write is in progress, lets the reader take a whole table or retry.
constexpr size_t kLabelBytes = 16;
std::atomic<char> g_labels[kHintActionCount][kLabelBytes] = {};
std::atomic<u32> g_sequence{0};
std::atomic<bool> g_space[kHintActionCount] = {};  // Space does the action too (shown beside its key)
u32 g_bindGeneration = ~0u;

std::atomic<double> g_skipHold{0.0};  // how far A has been held towards a skip, 0 to 1
std::atomic<bool> g_skippable{false};  // holding A would skip what plays now
std::atomic<i32> g_eventId{-1};        // the playing event's id, -1 for none
std::atomic<bool> g_hintsOn{true};
// Where the hints may show: field gameplay running (not the title, whose input falls back to the
// field's owner too) and no loading wheel up.
std::atomic<bool> g_inField{false};
std::atomic<bool> g_loading{false};
// Who owns the input, for the page: published here on the input thread, since MenuMouse::Get()'s
// first use takes a static's guard lock, which the page's thread must not.
std::atomic<InputOwner> g_owner{InputOwner::Field};

bool IsMouseButton(const Source &source) {
  switch (static_cast<rex::VirtualKey>(source.code)) {
  case rex::VirtualKey::kLButton:
  case rex::VirtualKey::kRButton:
  case rex::VirtualKey::kMButton:
  case rex::VirtualKey::kXButton1:
  case rex::VirtualKey::kXButton2:
    return true;
  default:
    return false;
  }
}

// The first keyboard key bound to an action, as its keycap reads; a mouse button if no key is.
std::string FirstKey(Action action) {
  std::string mouse;
  for (const Source &source : Bindings::Get().Sources(action)) {
    if (source.type != SourceKind::kKey)
      continue;
    if (!IsMouseButton(source))
      return KeyLegend(source);
    if (mouse.empty())
      mouse = KeyLegend(source);
  }
  return mouse;
}

void PublishLabels() {
  const u32 generation = Bindings::Get().Generation();
  if (generation == g_bindGeneration)
    return;
  g_bindGeneration = generation;
  g_sequence.fetch_add(1, std::memory_order_acq_rel);  // odd: being written
  for (int i = 0; i < kHintActionCount; ++i) {
    const std::string key = FirstKey(kHintActions[i]);
    const size_t n = std::min(key.size(), kLabelBytes - 1);
    for (size_t c = 0; c < kLabelBytes; ++c)
      g_labels[i][c].store(c < n ? key[c] : '\0', std::memory_order_relaxed);
    bool space = false;
    for (const Source &source : Bindings::Get().Sources(kHintActions[i]))
      space = space || (source.type == SourceKind::kKey &&
                        static_cast<rex::VirtualKey>(source.code) == rex::VirtualKey::kSpace && key != "Space");
    g_space[i].store(space, std::memory_order_relaxed);
  }
  g_sequence.fetch_add(1, std::memory_order_release);  // even: whole
}

// The playing event's id (eventNumber * 100 + sceneNumber), -1 for none.
i32 PlayingEventId() {
  for (size_t i = 0; i < IssEvent::LiveCount(); ++i) {
    const IssEvent event = IssEvent::LiveAt(i);
    if (event.Playing())
      return event.EventId();
  }
  return -1;
}

// Events START doesn't skip, so no hint offers to: the opening, whose credits play through, and any
// other the session finds, where a skip (a hold, or START itself) left the same event playing
// kSkipTakesSeconds later.
constexpr i32 kUnskippableEvents[] = {kOpeningEventId};
constexpr double kSkipTakesSeconds = 2.0;
std::vector<i32> g_unskippable;  // found this session; the input thread's alone

bool Unskippable(i32 eventId) {
  if (eventId < 0)
    return false;
  for (const i32 id : kUnskippableEvents)
    if (id == eventId)
      return true;
  return std::find(g_unskippable.begin(), g_unskippable.end(), eventId) != g_unskippable.end();
}

// Watches each skip: one that left the same event playing marks it unskippable.
void LearnSkips(i32 eventId, bool skipAsked) {
  using Clock = std::chrono::steady_clock;
  static i32 watched = -1;
  static Clock::time_point askedAt{};
  const Clock::time_point now = Clock::now();
  if (skipAsked && eventId >= 0) {
    watched = eventId;
    askedAt = now;
    return;
  }
  if (watched < 0 || std::chrono::duration<double>(now - askedAt).count() < kSkipTakesSeconds)
    return;
  if (eventId == watched && !Unskippable(watched) && g_unskippable.size() < 64)
    g_unskippable.push_back(watched);
  watched = -1;
}

// Holding A in a cutscene skips it, as START does (Action::SkipScene): a player's hand is on A, and
// a press of START (M) means reaching for it. A movie too, unless bd.skip_movies is off; a movie the
// game plays outside a cutscene takes the field's A (interact) as well. A battle's opening camera
// too, through the battle's own skip (battle_intro.h), unless bd.skip_battle_intros already skips
// every one. Browser builds, where the layout puts A on E and the left button.
void HoldToSkip() {
#if defined(__EMSCRIPTEN__)
  using Clock = std::chrono::steady_clock;
  static Clock::time_point since{};
  static bool skipped = false;
  const InputActions &actions = InputActions::Get();
  const bool movie = SofdecPlayer::Playing();
  const i32 eventId = PlayingEventId();
  g_eventId.store(eventId, std::memory_order_relaxed);
  LearnSkips(eventId, actions.Pressed(Action::SkipScene));
  const bool battleIntro = BattleIntroHoldMaySkip();
  const bool scene =
      ((MenuMouse::Get().Owner() == InputOwner::Event || movie) && !Unskippable(eventId)) || battleIntro;
  const bool allowed = !movie || bd::cvars::Get().skip_movies.Get();
  g_skippable.store(scene && allowed, std::memory_order_relaxed);
  const bool holding = scene && allowed && (actions.Held(Action::Confirm) || actions.Held(Action::Interact));
  if (!holding) {
    since = {};
    skipped = false;
    g_skipHold.store(0.0, std::memory_order_relaxed);
    return;
  }
  const Clock::time_point now = Clock::now();
  if (since == Clock::time_point{})
    since = now;
  const double held = std::chrono::duration<double>(now - since).count();
  g_skipHold.store(skipped ? 0.0 : std::min(held / kHoldToSkipSeconds, 1.0), std::memory_order_relaxed);
  if (!skipped && held >= kHoldToSkipSeconds) {
    if (battleIntro) {
      RequestBattleIntroSkip();
    } else {
      InputActions::Get().Force(Action::SkipScene);
      LearnSkips(eventId, true);
    }
    skipped = true;
  }
#endif
}

}  // namespace

void TickInputHints() {
  static bool bound = false;
  static rex::ScopeGuard watch;
  if (!bound) {
    bound = true;
    const auto apply = [](const bool &on) { g_hintsOn.store(on, std::memory_order_relaxed); };
    apply(bd::cvars::Get().input_hints.Get());
    watch = bd::cvars::Get().input_hints.Bind(apply);
  }
  const Game &game = Game::Get();
  // The loader keeps its now-loading animation's task between loads: on screen is what counts.
  g_loading.store(game.LoadingScreenUp() && game.Loader().NowLoadingAnime().IsVisible(), std::memory_order_relaxed);
  g_inField.store(game.FieldGameplayActive(), std::memory_order_relaxed);
  g_owner.store(MenuMouse::Get().Owner(), std::memory_order_relaxed);
  HoldToSkip();
  PublishLabels();
}

}  // namespace bd::engine

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>

// The page's control hints (page.js): who owns the input now, by name (a string literal), the key of
// one of kHintActions (in a buffer of the export's own, which only the page's main thread calls; ""
// for none), whether Space does it too, whether holding A would skip what plays, how far a hold has
// gone, and whether the hints are on (bd.input_hints). Atomics only: these run on the browser's main
// thread, which must take no lock.
extern "C" EMSCRIPTEN_KEEPALIVE const char *bd_web_input_owner() {
  return bd::engine::ToString(bd::engine::g_owner.load(std::memory_order_relaxed));
}
extern "C" EMSCRIPTEN_KEEPALIVE const char *bd_web_input_key(int hint) {
  using namespace bd::engine;
  static char out[kLabelBytes];
  out[0] = '\0';
  if (hint < 0 || hint >= kHintActionCount)
    return out;
  char copy[kLabelBytes];
  for (int attempt = 0; attempt < 8; ++attempt) {
    const u32 before = g_sequence.load(std::memory_order_acquire);
    if (before & 1u)
      continue;
    for (size_t c = 0; c < kLabelBytes; ++c)
      copy[c] = g_labels[hint][c].load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (g_sequence.load(std::memory_order_relaxed) != before)
      continue;
    copy[kLabelBytes - 1] = '\0';
    std::memcpy(out, copy, kLabelBytes);
    return out;
  }
  return out;
}
extern "C" EMSCRIPTEN_KEEPALIVE int bd_web_input_key_space(int hint) {
  using namespace bd::engine;
  return hint >= 0 && hint < kHintActionCount && g_space[hint].load(std::memory_order_relaxed) ? 1 : 0;
}
extern "C" EMSCRIPTEN_KEEPALIVE int bd_web_skippable() {
  return bd::engine::g_skippable.load(std::memory_order_relaxed) ? 1 : 0;
}
extern "C" EMSCRIPTEN_KEEPALIVE int bd_web_event_id() {
  return bd::engine::g_eventId.load(std::memory_order_relaxed);
}
extern "C" EMSCRIPTEN_KEEPALIVE double bd_web_skip_hold() {
  return bd::engine::g_skipHold.load(std::memory_order_relaxed);
}
extern "C" EMSCRIPTEN_KEEPALIVE int bd_web_input_hints() {
  return bd::engine::g_hintsOn.load(std::memory_order_relaxed) ? 1 : 0;
}
// 1 in field gameplay, 2 while the loading wheel is up (no hints then), 0 otherwise.
extern "C" EMSCRIPTEN_KEEPALIVE int bd_web_input_place() {
  if (bd::engine::g_loading.load(std::memory_order_relaxed))
    return 2;
  return bd::engine::g_inField.load(std::memory_order_relaxed) ? 1 : 0;
}
#endif
