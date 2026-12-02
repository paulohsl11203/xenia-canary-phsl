/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_AC6_FRAME_PACING_H_
#define XENIA_GPU_AC6_FRAME_PACING_H_

#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>

namespace xe {
namespace gpu {
namespace ac6 {

// Ace Combat 6 dynamic vblank pacing (ac6_dynamic_vblank), after AC6Recomp's
// ac6_dynamic_vblank. Raising framerate_limit above 60 makes the game, which
// presents every second vblank, run at more than 30 fps - but everything that
// the game paces by the vblank count also speeds up: the FMV movies, the
// in-engine cutscenes and the mission briefing / debriefing narration. So run
// the raised vblank rate only while the 3D world is rendering, and the native
// 60 Hz everywhere else.

// Wall-clock milliseconds of the last draw with the world / effects compositor
// pixel shader. It runs every frame the 3D world renders, and never in the 2D
// front-end (menus, briefings, movies).
inline std::atomic<int64_t> last_world_compositor_draw_ms{
    std::numeric_limits<int64_t>::min()};
// Wall-clock milliseconds of the last tick of an in-engine cutscene manager.
inline std::atomic<int64_t> last_cinematic_tick_ms{
    std::numeric_limits<int64_t>::min()};

constexpr uint64_t kWorldCompositorPixelShaderHash =
    UINT64_C(0x17E5E4AC3E713245);
constexpr int64_t kWorldCompositorDecayMs = 300;
constexpr int64_t kCinematicDecayMs = 100;
constexpr uint64_t kNativeVblankRate = 60;

inline int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

inline void NotifyWorldCompositorDraw() {
  last_world_compositor_draw_ms.store(NowMs(), std::memory_order_relaxed);
}

inline void NotifyCinematicTick() {
  last_cinematic_tick_ms.store(NowMs(), std::memory_order_relaxed);
}

inline bool WasRecent(const std::atomic<int64_t>& time_ms, int64_t decay_ms) {
  int64_t last = time_ms.load(std::memory_order_relaxed);
  return last != std::numeric_limits<int64_t>::min() &&
         NowMs() - last <= decay_ms;
}

// Whether the game is in free-runnable gameplay (the world rendering, and no
// in-engine cutscene playing).
inline bool IsGameplayActive() {
  return WasRecent(last_world_compositor_draw_ms, kWorldCompositorDecayMs) &&
         !WasRecent(last_cinematic_tick_ms, kCinematicDecayMs);
}

}  // namespace ac6
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_AC6_FRAME_PACING_H_
