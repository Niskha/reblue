/**
 * @file    platform/web_page.cpp
 * @brief   The browser page's controls, reached from the game's menus (platform/web_page.h).
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
//
// The page's hooks run on its main thread, which owns the document; the game's menus run on game
// threads. Every call is queued to the main thread and not waited for, so a game thread never waits
// on the page (and never takes a lock the page's thread could hold). The page reports fullscreen
// changes back through an exported function, read here from an atomic.
#include "platform/web_page.h"

#include <atomic>
#include <cstdint>

#if defined(__EMSCRIPTEN__)
#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>
#endif

namespace bd::platform::web {

namespace {

std::atomic<bool> g_fullscreen{false};
std::atomic<bool> g_first_frame_told{false};
#if defined(__EMSCRIPTEN__)
std::atomic<int> g_display_rate{60};
std::atomic<uint64_t> g_vsync_count{0};
std::atomic<uint64_t> g_vsync_stale{0};
#endif

#if defined(__EMSCRIPTEN__)

// What the main thread is asked to do.
enum class Call : intptr_t { kFullscreenOff, kFullscreenOn, kReport, kTelemetryOff, kTelemetryOn, kFirstFrame };

// clang-format off
EM_JS(void, bd_web_page_call_js, (int call), {
  var name = ['reblueSetFullscreen', 'reblueSetFullscreen', 'reblueReportProblem',
              'reblueSetTelemetry', 'reblueSetTelemetry', 'reblueGameShown'][call];
  var arg = [false, true, undefined, false, true, undefined][call];
  var hook = Module[name];
  if (typeof hook !== 'function') {
    return;
  }
  try {
    hook(arg);
  } catch (e) {
    err(name + ' threw: ' + e);
  }
});
// clang-format on

void OnMain(void* arg) {
  bd_web_page_call_js(static_cast<int>(reinterpret_cast<intptr_t>(arg)));
}

void Ask(Call call) {
  void* arg = reinterpret_cast<void*>(static_cast<intptr_t>(call));
  if (emscripten_is_main_runtime_thread()) {
    OnMain(arg);
    return;
  }
  emscripten_proxy_async(emscripten_proxy_get_system_queue(), emscripten_main_runtime_thread_id(), OnMain, arg);
}

#endif

}  // namespace

bool Available() {
#if defined(__EMSCRIPTEN__)
  return true;
#else
  return false;
#endif
}

bool Fullscreen() { return g_fullscreen.load(std::memory_order_relaxed); }

int DisplayRate() {
#if defined(__EMSCRIPTEN__)
  return g_display_rate.load(std::memory_order_relaxed);
#else
  return 0;
#endif
}

uint64_t VsyncCount() {
#if defined(__EMSCRIPTEN__)
  return g_vsync_count.load(std::memory_order_acquire);
#else
  return 0;
#endif
}

uint64_t VsyncStale() {
#if defined(__EMSCRIPTEN__)
  return g_vsync_stale.load(std::memory_order_acquire);
#else
  return 0;
#endif
}

void SetFullscreen(bool on) {
#if defined(__EMSCRIPTEN__)
  Ask(on ? Call::kFullscreenOn : Call::kFullscreenOff);
#else
  (void)on;
#endif
}

void ReportProblem() {
#if defined(__EMSCRIPTEN__)
  Ask(Call::kReport);
#endif
}

void TelemetryChanged(bool on) {
#if defined(__EMSCRIPTEN__)
  Ask(on ? Call::kTelemetryOn : Call::kTelemetryOff);
#else
  (void)on;
#endif
}

void FirstFrameShown() {
  if (g_first_frame_told.load(std::memory_order_relaxed) || g_first_frame_told.exchange(true)) {
    return;
  }
#if defined(__EMSCRIPTEN__)
  Ask(Call::kFirstFrame);
#endif
}

}  // namespace bd::platform::web

#if defined(__EMSCRIPTEN__)
// The page calls this (Module._bd_web_fullscreen_changed) whenever it enters or leaves fullscreen,
// including when the player leaves it by holding Esc.
extern "C" EMSCRIPTEN_KEEPALIVE void bd_web_fullscreen_changed(int on) {
  bd::platform::web::g_fullscreen.store(on != 0, std::memory_order_relaxed);
}

// The page calls this (Module._bd_web_display_rate) with the display's refresh rate, measured from
// its animation frames, when it changes. Untrusted as any page value: kept within 24 to 500 Hz.
extern "C" EMSCRIPTEN_KEEPALIVE void bd_web_display_rate(int hz) {
  bd::platform::web::g_display_rate.store(hz < 24 ? 24 : (hz > 500 ? 500 : hz), std::memory_order_relaxed);
}

// The page calls this (Module._bd_web_vsync) from each of its animation frames: one refresh more,
// and whether the game drew a new frame since the refresh before (fresh). Atomics only, on the page's
// main thread.
extern "C" EMSCRIPTEN_KEEPALIVE void bd_web_vsync(int fresh) {
  if (!fresh)
    bd::platform::web::g_vsync_stale.fetch_add(1, std::memory_order_relaxed);
  bd::platform::web::g_vsync_count.fetch_add(1, std::memory_order_release);
}
#endif
