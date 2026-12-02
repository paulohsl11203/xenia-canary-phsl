/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Ace Combat 6 native-resolution effects, ported from AC6Recomp
// (github.com/sal063/AC6_recomp, src/ac6_backend_fixes/ac6_fullres_effects).
//
// The game renders its effects chain (clouds, smoke, explosions) into a
// 640x360 4xMSAA surface that is composited over the 1280x720 scene. This
// rewrites the game so that chain is 1280x720 1xMSAA instead - the same 720
// EDRAM tiles, so the game's EDRAM layout doesn't move:
// - Static code patches: the buffer registrations of the resolve texture
//   (0x8004) and the EDRAM surface (0x8008), the effects compositor input
//   texture headers and render targets, and a larger shared texture pool.
// - Dynamic hooks (guest calls redirected to host handlers that adjust the
//   arguments and call the original function): the effects module's viewport
//   (except the silhouette downscaler, which must keep 640x360), and the
//   orchestrator's 640x360 view objects.
// The draw-time parts (silhouette downscaler target and mask crop) are in the
// Direct3D 12 command processor.

#include "xenia/kernel/ac6_patches.h"

#include <atomic>
#include <cstddef>

#include "xenia/base/byte_order.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/cpu/function.h"
#include "xenia/cpu/ppc/ppc_context.h"
#include "xenia/cpu/processor.h"
#include "xenia/cpu/xex_module.h"
#include "xenia/gpu/ac6_frame_pacing.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/memory.h"

DECLARE_bool(ac6_fullres_effects);
DECLARE_bool(ac6_dynamic_vblank);

namespace xe {
namespace kernel {

namespace {

constexpr uint32_t kAc6TitleId = 0x4E4D07D1;

enum class SiteKind {
  // Replace the instruction word.
  kWord,
  // Only verify the word (identifies the right code).
  kVerify,
  // Redirect a `bl` to one of the stubs.
  kBlViewportStub,
  kBlViewObject1Stub,
  // Redirect a function pointer (virtual table entry) to one of the stubs.
  kPtrViewObject1Stub,
  kPtrViewObject2Stub,
  kPtrCinematicDdStub,
  kPtrCinematicEmStub,
};

enum class Feature {
  // ac6_fullres_effects.
  kFullresEffects,
  // ac6_dynamic_vblank.
  kDynamicVblank,
};

struct Site {
  uint32_t address;
  uint32_t expected;
  uint32_t replacement;
  SiteKind kind;
  Feature feature = Feature::kFullresEffects;
};

struct GameVersion {
  const char* name;
  // D3DDevice_SetViewport called by the effects module.
  uint32_t set_viewport;
  // The orchestrator's view builder methods.
  uint32_t view_object_1;
  uint32_t view_object_2;
  // The in-engine cutscene managers' per-frame Exec (CAce6DemoManager and
  // CX360DemoManagerEM), which only run while a cutscene plays.
  uint32_t cinematic_dd;
  uint32_t cinematic_em;
  // Free (zero) space after the code section for the three stubs, 8 bytes
  // each.
  uint32_t stubs;
  const Site* sites;
  size_t site_count;
};

// The same edits in both executables, which only differ in addresses.
// li r5, 0x168 -> 0x2D0; li r4, 0x280 -> 0x500; li r6, 4 -> 1; li r6, 2 -> 0;
// mr r3, r30 -> addis r3, r30, 0x180 (texture pool reserve + 24 MB).
constexpr Site kTitleUpdateSites[] = {
    // Buffer registration: 0x8004 (resolve texture) 640x360 -> 1280x720.
    {0x821D5D78, 0x38A00168, 0x38A002D0, SiteKind::kWord},
    {0x821D5D7C, 0x38800280, 0x38800500, SiteKind::kWord},
    {0x821D5D80, 0x60638004, 0, SiteKind::kVerify},
    // 0x8008 (EDRAM surface) 640x360 4xMSAA -> 1280x720 1xMSAA.
    {0x821D5E58, 0x38C00004, 0x38C00001, SiteKind::kWord},
    {0x821D5E5C, 0x38A00168, 0x38A002D0, SiteKind::kWord},
    {0x821D5E60, 0x38800280, 0x38800500, SiteKind::kWord},
    {0x821D5E64, 0x60638008, 0, SiteKind::kVerify},
    // Shared texture pool reserve.
    {0x82334608, 0x7FC3F378, 0x3C7E0180, SiteKind::kWord},
    // Effects compositor input texture headers.
    {0x820AEA00, 0x38800168, 0x388002D0, SiteKind::kWord},
    {0x820AEA04, 0x38600280, 0x38600500, SiteKind::kWord},
    {0x820AEA58, 0x38800168, 0x388002D0, SiteKind::kWord},
    {0x820AEA5C, 0x38600280, 0x38600500, SiteKind::kWord},
    // Effects render targets, 4xMSAA -> 1xMSAA.
    {0x820AEB80, 0x38C00002, 0x38C00000, SiteKind::kWord},
    {0x820AEB88, 0x38800168, 0x388002D0, SiteKind::kWord},
    {0x820AEB8C, 0x38600280, 0x38600500, SiteKind::kWord},
    {0x820AEBB4, 0x38C00002, 0x38C00000, SiteKind::kWord},
    {0x820AEBC4, 0x38800168, 0x388002D0, SiteKind::kWord},
    {0x820AEBC8, 0x38600280, 0x38600500, SiteKind::kWord},
    // Hooks.
    {0x820AF554, 0x4812E5B5, 0, SiteKind::kBlViewportStub},
    {0x823496E0, 0x48007BC9, 0, SiteKind::kBlViewObject1Stub},
    {0x823498E0, 0x480079C9, 0, SiteKind::kBlViewObject1Stub},
    {0x82086618, 0x823512A8, 0, SiteKind::kPtrViewObject1Stub},
    {0x82086620, 0x82351340, 0, SiteKind::kPtrViewObject2Stub},
    // Cutscene manager virtual tables.
    {0x82063010, 0x82184840, 0, SiteKind::kPtrCinematicDdStub,
     Feature::kDynamicVblank},
    {0x82063168, 0x82185AE8, 0, SiteKind::kPtrCinematicEmStub,
     Feature::kDynamicVblank},
};

constexpr Site kDiscSites[] = {
    {0x821D52A8, 0x38A00168, 0x38A002D0, SiteKind::kWord},
    {0x821D52AC, 0x38800280, 0x38800500, SiteKind::kWord},
    {0x821D52B0, 0x60638004, 0, SiteKind::kVerify},
    {0x821D5388, 0x38C00004, 0x38C00001, SiteKind::kWord},
    {0x821D538C, 0x38A00168, 0x38A002D0, SiteKind::kWord},
    {0x821D5390, 0x38800280, 0x38800500, SiteKind::kWord},
    {0x821D5394, 0x60638008, 0, SiteKind::kVerify},
    {0x82331C88, 0x7FC3F378, 0x3C7E0180, SiteKind::kWord},
    {0x820AE9E8, 0x38800168, 0x388002D0, SiteKind::kWord},
    {0x820AE9EC, 0x38600280, 0x38600500, SiteKind::kWord},
    {0x820AEA40, 0x38800168, 0x388002D0, SiteKind::kWord},
    {0x820AEA44, 0x38600280, 0x38600500, SiteKind::kWord},
    {0x820AEB68, 0x38C00002, 0x38C00000, SiteKind::kWord},
    {0x820AEB70, 0x38800168, 0x388002D0, SiteKind::kWord},
    {0x820AEB74, 0x38600280, 0x38600500, SiteKind::kWord},
    {0x820AEB9C, 0x38C00002, 0x38C00000, SiteKind::kWord},
    {0x820AEBAC, 0x38800168, 0x388002D0, SiteKind::kWord},
    {0x820AEBB0, 0x38600280, 0x38600500, SiteKind::kWord},
    {0x820AF53C, 0x4812DAED, 0, SiteKind::kBlViewportStub},
    {0x82346DB8, 0x48007B51, 0, SiteKind::kBlViewObject1Stub},
    {0x82346FB8, 0x48007951, 0, SiteKind::kBlViewObject1Stub},
    {0x82086398, 0x8234E908, 0, SiteKind::kPtrViewObject1Stub},
    {0x820863A0, 0x8234E9A0, 0, SiteKind::kPtrViewObject2Stub},
    {0x82062F50, 0x82184460, 0, SiteKind::kPtrCinematicDdStub,
     Feature::kDynamicVblank},
    {0x820630A8, 0x821856F8, 0, SiteKind::kPtrCinematicEmStub,
     Feature::kDynamicVblank},
};

constexpr GameVersion kGameVersions[] = {
    {"title update", 0x821DDB08, 0x823512A8, 0x82351340, 0x82184840, 0x82185AE8,
     0x823D9BD0, kTitleUpdateSites, sizeof(kTitleUpdateSites) / sizeof(Site)},
    {"disc", 0x821DD028, 0x8234E908, 0x8234E9A0, 0x82184460, 0x821856F8,
     0x823D0C70, kDiscSites, sizeof(kDiscSites) / sizeof(Site)},
};

constexpr uint32_t kStubSize = 8;
constexpr uint32_t kStubCount = 5;

std::atomic<uint32_t> g_set_viewport{0};
std::atomic<uint32_t> g_view_object_1{0};
std::atomic<uint32_t> g_view_object_2{0};
std::atomic<uint32_t> g_cinematic_dd{0};
std::atomic<uint32_t> g_cinematic_em{0};

#define AC6_FX_LOG_ONCE(...)                 \
  do {                                       \
    static std::atomic<bool> logged_{false}; \
    if (!logged_.exchange(true)) {           \
      XELOGI(__VA_ARGS__);                   \
    }                                        \
  } while (false)

uint32_t LoadGuestU32(Memory* memory, uint32_t address) {
  return xe::load_and_swap<uint32_t>(memory->TranslateVirtual(address));
}

void StoreGuestU32(Memory* memory, uint32_t address, uint32_t value) {
  xe::store_and_swap<uint32_t>(memory->TranslateVirtual(address), value);
}

// Writes a word of the loaded executable, which may be in read-only pages.
void PatchGuestU32(Memory* memory, uint32_t address, uint32_t value) {
  BaseHeap* heap = memory->LookupHeap(address);
  if (!heap) {
    return;
  }
  uint32_t old_protect = 0;
  heap->QueryProtect(address, &old_protect);
  heap->Protect(address, 4, kMemoryProtectRead | kMemoryProtectWrite);
  StoreGuestU32(memory, address, value);
  heap->Protect(address, 4, old_protect);
}

// Runs the original guest function on the current context, as if the hooked
// call went straight to it.
void CallOriginal(cpu::ppc::PPCContext* ppc_context, KernelState* kernel_state,
                  uint32_t function) {
  uint64_t lr = ppc_context->lr;
  kernel_state->processor()->ExecuteRaw(ppc_context->thread_state, function);
  ppc_context->lr = lr;
}

// Whether render target 0 bound on the device is k_32_FLOAT - true only for
// the silhouette downscaler among the effects module's passes. The bound
// surface is at device + 12432, its packed format at surface + 40.
bool RenderTarget0IsR32Float(Memory* memory, uint32_t device) {
  if (!device) {
    return false;
  }
  uint32_t rt0 = LoadGuestU32(memory, device + 12432);
  if (!rt0) {
    return false;
  }
  return (LoadGuestU32(memory, rt0 + 40) & 0x3F) == 36;
}

// D3DDevice_SetViewport(device = r3, viewport = r4: {X, Y, Width, Height,
// MinZ, MaxZ}) from the effects module: lift 640x360 to 1280x720, except for
// the silhouette downscaler (a fixed 2:1 box filter - with a 1280-wide output
// it would read 0...2560 from its 1280-wide input and wrap).
void ViewportHook(cpu::ppc::PPCContext* ppc_context,
                  KernelState* kernel_state) {
  Memory* memory = kernel_state->memory();
  uint32_t viewport = uint32_t(ppc_context->r[4]);
  bool patched = false;
  if (viewport && LoadGuestU32(memory, viewport + 8) == 640 &&
      LoadGuestU32(memory, viewport + 12) == 360 &&
      !RenderTarget0IsR32Float(memory, uint32_t(ppc_context->r[3]))) {
    StoreGuestU32(memory, viewport + 8, 1280);
    StoreGuestU32(memory, viewport + 12, 720);
    patched = true;
    AC6_FX_LOG_ONCE("AC6 full-res effects: effects viewport -> 1280x720");
  }
  CallOriginal(ppc_context, kernel_state, g_set_viewport.load());
  if (patched) {
    StoreGuestU32(memory, viewport + 8, 640);
    StoreGuestU32(memory, viewport + 12, 360);
  }
}

// The orchestrator's view builders construct textures from object fields:
// width at [obj + 12], height at [obj + 16]. The backing allocation is sized
// by a caller-provided argument (r4 or r5), so only when one of them is a known
// 640x360 size (0xF0000 - 8888 tiled, 0x43800 - k_8 tiled) is it scaled by 4
// along with the dimensions.
void PatchViewObjectDimensions(cpu::ppc::PPCContext* ppc_context,
                               Memory* memory) {
  uint32_t object = uint32_t(ppc_context->r[3]);
  if (!object || LoadGuestU32(memory, object + 12) != 640 ||
      LoadGuestU32(memory, object + 16) != 360) {
    return;
  }
  auto is_known_size = [](uint32_t size) {
    return size == 0xF0000 || size == 0x43800;
  };
  if (is_known_size(uint32_t(ppc_context->r[4]))) {
    ppc_context->r[4] = uint64_t(uint32_t(ppc_context->r[4])) * 4;
  } else if (is_known_size(uint32_t(ppc_context->r[5]))) {
    ppc_context->r[5] = uint64_t(uint32_t(ppc_context->r[5])) * 4;
  } else {
    return;
  }
  StoreGuestU32(memory, object + 12, 1280);
  StoreGuestU32(memory, object + 16, 720);
  AC6_FX_LOG_ONCE(
      "AC6 full-res effects: orchestrator view objects -> "
      "1280x720");
}

void ViewObject1Hook(cpu::ppc::PPCContext* ppc_context,
                     KernelState* kernel_state) {
  PatchViewObjectDimensions(ppc_context, kernel_state->memory());
  CallOriginal(ppc_context, kernel_state, g_view_object_1.load());
}

void ViewObject2Hook(cpu::ppc::PPCContext* ppc_context,
                     KernelState* kernel_state) {
  PatchViewObjectDimensions(ppc_context, kernel_state->memory());
  CallOriginal(ppc_context, kernel_state, g_view_object_2.load());
}

// An in-engine cutscene ticked this frame - keep the native vblank rate while
// it plays (ac6_dynamic_vblank), so it doesn't run too fast.
void CinematicDdHook(cpu::ppc::PPCContext* ppc_context,
                     KernelState* kernel_state) {
  gpu::ac6::NotifyCinematicTick();
  CallOriginal(ppc_context, kernel_state, g_cinematic_dd.load());
}

void CinematicEmHook(cpu::ppc::PPCContext* ppc_context,
                     KernelState* kernel_state) {
  gpu::ac6::NotifyCinematicTick();
  CallOriginal(ppc_context, kernel_state, g_cinematic_em.load());
}

uint32_t EncodeBl(uint32_t from, uint32_t to) {
  return 0x48000001 | ((to - from) & 0x03FFFFFC);
}

// Declares a guest function at `address` that calls `handler`, the same way
// kernel import thunks are set up (sc 2 = call the extern handler, blr).
bool InstallStub(Memory* memory, cpu::XexModule* xex_module, uint32_t address,
                 cpu::GuestFunction::ExternHandler handler) {
  PatchGuestU32(memory, address, 0x44000042);      // sc 2
  PatchGuestU32(memory, address + 4, 0x4E800020);  // blr
  cpu::Function* function = nullptr;
  xex_module->DeclareFunction(address, &function);
  if (!function || !function->is_guest()) {
    return false;
  }
  function->set_end_address(address + kStubSize - 4);
  static_cast<cpu::GuestFunction*>(function)->SetupExtern(handler, nullptr);
  function->set_status(cpu::Symbol::Status::kDeclared);
  return true;
}

}  // namespace

void ApplyAc6Patches(KernelState* kernel_state, uint32_t title_id,
                     cpu::XexModule* xex_module) {
  bool fullres_effects = cvars::ac6_fullres_effects;
  bool dynamic_vblank = cvars::ac6_dynamic_vblank;
  if ((!fullres_effects && !dynamic_vblank) || title_id != kAc6TitleId ||
      !xex_module) {
    return;
  }
  Memory* memory = kernel_state->memory();

  const GameVersion* version = nullptr;
  for (const GameVersion& candidate : kGameVersions) {
    bool matches = true;
    for (size_t i = 0; i < candidate.site_count && matches; ++i) {
      const Site& site = candidate.sites[i];
      matches = LoadGuestU32(memory, site.address) == site.expected;
    }
    for (uint32_t i = 0; i < kStubSize * kStubCount / 4 && matches; ++i) {
      matches = LoadGuestU32(memory, candidate.stubs + i * 4) == 0;
    }
    if (matches) {
      version = &candidate;
      break;
    }
  }
  if (!version) {
    XELOGW("AC6 patches: unrecognized executable version - not applied");
    return;
  }

  g_set_viewport = version->set_viewport;
  g_view_object_1 = version->view_object_1;
  g_view_object_2 = version->view_object_2;
  g_cinematic_dd = version->cinematic_dd;
  g_cinematic_em = version->cinematic_em;
  uint32_t viewport_stub = version->stubs;
  uint32_t view_object_1_stub = version->stubs + kStubSize;
  uint32_t view_object_2_stub = version->stubs + kStubSize * 2;
  uint32_t cinematic_dd_stub = version->stubs + kStubSize * 3;
  uint32_t cinematic_em_stub = version->stubs + kStubSize * 4;
  bool stubs_installed = true;
  if (fullres_effects) {
    stubs_installed =
        stubs_installed &&
        InstallStub(memory, xex_module, viewport_stub, ViewportHook) &&
        InstallStub(memory, xex_module, view_object_1_stub, ViewObject1Hook) &&
        InstallStub(memory, xex_module, view_object_2_stub, ViewObject2Hook);
  }
  if (dynamic_vblank) {
    stubs_installed =
        stubs_installed &&
        InstallStub(memory, xex_module, cinematic_dd_stub, CinematicDdHook) &&
        InstallStub(memory, xex_module, cinematic_em_stub, CinematicEmHook);
  }
  if (!stubs_installed) {
    XELOGE("AC6 patches: failed to install the hooks - not applied");
    for (uint32_t i = 0; i < kStubSize * kStubCount / 4; ++i) {
      PatchGuestU32(memory, version->stubs + i * 4, 0);
    }
    return;
  }

  for (size_t i = 0; i < version->site_count; ++i) {
    const Site& site = version->sites[i];
    bool enabled = site.feature == Feature::kFullresEffects ? fullres_effects
                                                            : dynamic_vblank;
    if (!enabled) {
      continue;
    }
    switch (site.kind) {
      case SiteKind::kWord:
        PatchGuestU32(memory, site.address, site.replacement);
        break;
      case SiteKind::kVerify:
        break;
      case SiteKind::kBlViewportStub:
        PatchGuestU32(memory, site.address,
                      EncodeBl(site.address, viewport_stub));
        break;
      case SiteKind::kBlViewObject1Stub:
        PatchGuestU32(memory, site.address,
                      EncodeBl(site.address, view_object_1_stub));
        break;
      case SiteKind::kPtrViewObject1Stub:
        PatchGuestU32(memory, site.address, view_object_1_stub);
        break;
      case SiteKind::kPtrViewObject2Stub:
        PatchGuestU32(memory, site.address, view_object_2_stub);
        break;
      case SiteKind::kPtrCinematicDdStub:
        PatchGuestU32(memory, site.address, cinematic_dd_stub);
        break;
      case SiteKind::kPtrCinematicEmStub:
        PatchGuestU32(memory, site.address, cinematic_em_stub);
        break;
    }
  }
  XELOGI(
      "AC6 patches: applied to the {} executable (full-res effects: {}, "
      "dynamic vblank: {})",
      version->name, fullres_effects, dynamic_vblank);
}

}  // namespace kernel
}  // namespace xe
