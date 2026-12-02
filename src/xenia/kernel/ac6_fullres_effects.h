/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_KERNEL_AC6_FULLRES_EFFECTS_H_
#define XENIA_KERNEL_AC6_FULLRES_EFFECTS_H_

#include <cstdint>

namespace xe {
namespace cpu {
class XexModule;
}  // namespace cpu
namespace kernel {
class KernelState;

// Ace Combat 6: draw the clouds, smoke and explosions at the full scene
// resolution instead of the half resolution the game uses (port of
// AC6Recomp's ac6_fullres_effects). Applied to the loaded main executable when
// the ac6_fullres_effects option is enabled. Supports the disc executable and
// the title update; does nothing for any other executable.
void ApplyAc6FullresEffects(KernelState* kernel_state, uint32_t title_id,
                            cpu::XexModule* xex_module);

}  // namespace kernel
}  // namespace xe

#endif  // XENIA_KERNEL_AC6_FULLRES_EFFECTS_H_
