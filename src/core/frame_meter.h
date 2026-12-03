/**
 * @file    core/frame_meter.h
 * @brief   Frame time, CPU main, CPU render and GPU time for the perf overlay.
 *          Every entry point is a no-op while the overlay is off.
 *
 * @copyright Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *            All rights reserved.
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#pragma once

#include <atomic>
#include <mutex>
#include <optional>

#include <rex/types.h>

namespace bd {

inline constexpr u32 kFrameMeterGraphPoints = 120;

enum class FrameBound : u8 { None, CPUMain, CPURender, GPU };

// What the perf overlay shows, in the order its hotkey steps through them: the frame rate alone;
// with frame times and the CPU; with the game data's network traffic too; with the GPU's time.
enum class OverlayLevel : int { Off, Simple, Detailed, Network, GPU };
inline constexpr int kOverlayLevels = 5;

// The level after level, wrapping to Off.
constexpr OverlayLevel NextOverlayLevel(OverlayLevel level) {
  return static_cast<OverlayLevel>((static_cast<int>(level) + 1) % kOverlayLevels);
}

class FrameMeter {
public:
  struct Sample {
    f64 fps = 0.0;
    f64 frameMs = 0.0;
    f64 worstMs = 0.0;
    f64 mainMs = 0.0;
    f64 renderMs = 0.0;
    f64 gpuMs = 0.0;
    bool gpuAvailable = true;
    FrameBound bound = FrameBound::None;
    f32 graph[kFrameMeterGraphPoints] = {};
    u32 graphCount = 0;
  };

  static FrameMeter &Get();

  // Shown at all (any level but Off). Any thread: the level is a lone atomic, so the page's
  // hotkey (platform/web_page.h) steps it from the browser's main thread without a lock.
  bool On() const;
  OverlayLevel Level() const;
  void SetLevel(OverlayLevel level);
  // Steps to the next level and returns it.
  OverlayLevel CycleLevel();
  // bd.perf_overlay on means Detailed, as the overlay was before it had levels; it is followed
  // when it changes (the console). Call once the settings are loaded.
  void FollowSetting();

  void TickBegin();
  void TickEnd();

  void RenderBegin();
  void RenderEnd();

  void GPUTime(f64 ms);
  void GPUUnavailable();
  // The last second's figures as atomics, for a reader that must take no lock: the browser page,
  // which draws the counter itself (ImGui doesn't draw on WebGPU). Negative until the first second.
  enum class Figure : int { Fps, FrameMs, WorstMs, MainMs, RenderMs, Count };
  f64 Published(Figure figure) const;

  void Present();

  std::optional<Sample> Read() const;

private:
  static constexpr u32 kHistory = 1024;

  struct HistoryEntry {
    u64 ns;
    f32 ms;
  };

  constexpr FrameMeter() = default;
  FrameMeter(const FrameMeter &) = delete;
  FrameMeter &operator=(const FrameMeter &) = delete;

  void ResetAccumulators();

  std::atomic<u64> tickStartNs_{0};
  std::atomic<u64> tickNs_{0};
  std::atomic<u32> tickCount_{0};
  std::atomic<u64> renderNs_{0};
  std::atomic<u32> renderCount_{0};
  std::atomic<u64> gpuNs_{0};
  std::atomic<u32> gpuCount_{0};
  std::atomic<bool> gpuUnavailable_{false};
  std::atomic<int> level_{static_cast<int>(OverlayLevel::Off)};
  std::atomic<f64> published_[static_cast<int>(Figure::Count)] = {-1.0, -1.0, -1.0, -1.0, -1.0};

  // The present thread owns everything up to the snapshot, so only the snapshot
  // needs the lock.
  bool wasOn_ = false;
  u64 lastNs_ = 0;
  u64 windowStartNs_ = 0;
  u32 windowFrames_ = 0;
  f32 ring_[kFrameMeterGraphPoints] = {};
  u32 ringHead_ = 0;
  u32 ringCount_ = 0;
  HistoryEntry history_[kHistory] = {};
  u32 historyHead_ = 0;
  u32 historyCount_ = 0;

  mutable std::mutex snapshotMutex_;
  Sample snapshot_;
  bool snapshotValid_ = false;

  // Built at compile time (constinit), not on first use: the page's exports (browser builds) read
  // it on the browser's main thread, where a function-local static's first use takes the guard's
  // lock, and the page could get there first (an abort in __cxa_guard_release, 2026-12-03).
  static FrameMeter instance_;
};

const char *ToString(FrameBound bound);

} // namespace bd
