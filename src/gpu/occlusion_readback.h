/**
 * @file    gpu/occlusion_readback.h
 * @brief   When a frame slot's sun occlusion count is read back, and when it is copied again.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 *
 * Kept free of the device and the SDK so it can be tested on its own
 * (tests/reblue-web in the re:Blue Web repository).
 */
#pragma once

namespace bd::gpu::occlusion {

// One frame slot's readback: End copies the slot's count into its readback buffer, and the slot's
// next Begin reads it.
//
// A native backend's data is there by then: the slot's fence was awaited before the frame began.
// WebGPU's fences don't wait and the data comes when the browser answers the buffer's map, so
// reading it then waited on the render thread for that answer (6% of its time in Firefox,
// 2026-12-05). So Begin reads the count only once it has arrived (isMapReady(), which doesn't wait;
// always true on a native backend) and keeps the last count meanwhile, and End doesn't copy over a
// count that hasn't been read: a new copy would put the readback's answer off again, and on a slow
// enough browser no count would ever arrive. A count that hasn't come after kMaxWaits of the slot's
// frames (1 to 2 s at 60 to 120 frames a second; a map is answered within a few) is given up, so a
// readback that never answers (its device gone) doesn't hold the count where it was for good.
class Readback {
public:
  static constexpr int kMaxWaits = 120;

  // At Begin: whether to read the count now, given whether the readback's data has arrived. Reading
  // takes it.
  bool Read(bool arrived) {
    if (!pending_)
      return false;
    if (!arrived) {
      if (++waits_ >= kMaxWaits) {
        pending_ = false;
        waits_ = 0;
      }
      return false;
    }
    pending_ = false;
    waits_ = 0;
    return true;
  }

  // At End: whether to copy this frame's count into the readback. Copying makes it pending.
  bool Copy() {
    if (pending_)
      return false;
    pending_ = true;
    return true;
  }

  // Whether a copied count waits to be read.
  bool Pending() const { return pending_; }

private:
  bool pending_ = false;
  int waits_ = 0;
};

}  // namespace bd::gpu::occlusion
