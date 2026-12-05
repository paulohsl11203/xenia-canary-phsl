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

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <limits>
#include <mutex>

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
DECLARE_bool(ac6_effect_mode_fix);
DECLARE_bool(ac6_cutscene_resync);
DECLARE_bool(ac6_skip_intro);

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
  kPtrEffectDispatchStub,
  kPtrStartUpUpdateStub,
};

enum class Feature {
  // ac6_fullres_effects.
  kFullresEffects,
  // ac6_dynamic_vblank or ac6_cutscene_resync.
  kCinematic,
  // ac6_effect_mode_fix.
  kEffectMode,
  // ac6_skip_intro.
  kSkipIntro,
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
  // The worker pool Submit(tag, thread, job, arg), the effect managers' job
  // dispatcher (virtual table slot +4), and its update targets.
  uint32_t effect_submit;
  uint32_t effect_dispatch;
  uint32_t effect_update_0;
  uint32_t effect_update_1;
  // The update (virtual table slot +0x10) shared by the layout-driven mode
  // tasks, used by CModeTaskStartUp for the boot logos.
  uint32_t startup_update;
  // The main code section, scanned for the calls to effect_submit.
  uint32_t text_start;
  uint32_t text_end;
  // Free (zero) space after the BINK code section for the stubs, 8 bytes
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
     Feature::kCinematic},
    {0x82063168, 0x82185AE8, 0, SiteKind::kPtrCinematicEmStub,
     Feature::kCinematic},
    // Effect job submit (mflr r12) and dispatcher (mode word offset, update
    // calls), and the dispatcher slots of the two effect manager classes.
    {0x821D5548, 0x7D8802A6, 0, SiteKind::kVerify},
    {0x822B5904, 0x616B1E84, 0, SiteKind::kVerify},
    {0x822B5944, 0x4BFFD5AD, 0, SiteKind::kVerify},
    {0x822B595C, 0x4BFFFB6D, 0, SiteKind::kVerify},
    {0x82057CC0, 0x822B58F0, 0, SiteKind::kPtrEffectDispatchStub,
     Feature::kEffectMode},
    {0x82058380, 0x822B58F0, 0, SiteKind::kPtrEffectDispatchStub,
     Feature::kEffectMode},
    // ac6_skip_intro: CModeTaskStartUp hands over to the title screen
    // creator instead of the opening movie one (lwz r11,0x1AD8 -> 0x1AE4).
    {0x821B6058, 0x816B1AD8, 0x816B1AE4, SiteKind::kWord, Feature::kSkipIntro},
    // ac6_skip_intro: CModeTaskStartUp's update (virtual table slot +0x10),
    // to cut the boot logos short.
    {0x82065534, 0x821B1188, 0, SiteKind::kPtrStartUpUpdateStub,
     Feature::kSkipIntro},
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
     Feature::kCinematic},
    {0x820630A8, 0x821856F8, 0, SiteKind::kPtrCinematicEmStub,
     Feature::kCinematic},
    {0x821D4A78, 0x7D8802A6, 0, SiteKind::kVerify},
    {0x822B325C, 0x616B1E84, 0, SiteKind::kVerify},
    {0x822B329C, 0x4BFFD5AD, 0, SiteKind::kVerify},
    {0x822B32B4, 0x4BFFFB6D, 0, SiteKind::kVerify},
    {0x82057BE0, 0x822B3248, 0, SiteKind::kPtrEffectDispatchStub,
     Feature::kEffectMode},
    {0x820582A0, 0x822B3248, 0, SiteKind::kPtrEffectDispatchStub,
     Feature::kEffectMode},
    {0x821B55F0, 0x816B1A78, 0x816B1A84, SiteKind::kWord, Feature::kSkipIntro},
    {0x82065454, 0x82197018, 0, SiteKind::kPtrStartUpUpdateStub,
     Feature::kSkipIntro},
};

constexpr GameVersion kGameVersions[] = {
    {"title update", 0x821DDB08, 0x823512A8, 0x82351340, 0x82184840, 0x82185AE8,
     0x821D5548, 0x822B58F0, 0x822B54C8, 0x822B2EF0, 0x821B1188, 0x82090000,
     0x823D9BCC, 0x823EA400, kTitleUpdateSites,
     sizeof(kTitleUpdateSites) / sizeof(Site)},
    {"disc", 0x821DD028, 0x8234E908, 0x8234E9A0, 0x82184460, 0x821856F8,
     0x821D4A78, 0x822B3248, 0x822B2E20, 0x822B0848, 0x82197018, 0x82090000,
     0x823D0C6C, 0x823E1600, kDiscSites, sizeof(kDiscSites) / sizeof(Site)},
};

constexpr uint32_t kStubSize = 8;
constexpr uint32_t kStubCount = 8;

std::atomic<uint32_t> g_set_viewport{0};
std::atomic<uint32_t> g_view_object_1{0};
std::atomic<uint32_t> g_view_object_2{0};
std::atomic<uint32_t> g_cinematic_dd{0};
std::atomic<uint32_t> g_cinematic_em{0};
std::atomic<uint32_t> g_effect_submit{0};
std::atomic<uint32_t> g_effect_dispatch{0};
std::atomic<uint32_t> g_effect_update_0{0};
std::atomic<uint32_t> g_effect_update_1{0};
std::atomic<uint32_t> g_effect_dispatch_stub{0};
std::atomic<uint32_t> g_startup_update{0};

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

// ac6_cutscene_resync (from AC6Recomp): the in-engine cutscene sequencers
// tick their timeline once per rendered frame, while the audio plays in real
// time, so a long frame puts the picture permanently behind the sound. Per
// frame, compare the ticks issued with the ticks the elapsed real time (which
// the audio follows) calls for at the native 30 per second, and while 2 or
// more are missing, run up to 3 extra ticks - a bounded frame skip.
constexpr int64_t kCutsceneSessionResetMs = 1500;
constexpr int64_t kCutsceneMaxExtraTicks = 3;

struct CutsceneSession {
  uint32_t function = 0;
  int64_t start_ms = 0;
  int64_t last_exec_ms = std::numeric_limits<int64_t>::min();
  int64_t ticks_issued = 0;
};
// Only used on the game thread.
CutsceneSession g_cutscene_session;

void CinematicHook(cpu::ppc::PPCContext* ppc_context, KernelState* kernel_state,
                   uint32_t function) {
  gpu::ac6::NotifyCinematicTick();
  if (!cvars::ac6_cutscene_resync) {
    CallOriginal(ppc_context, kernel_state, function);
    return;
  }
  int64_t now_ms = gpu::ac6::NowMs();
  CutsceneSession& session = g_cutscene_session;
  if (session.function != function ||
      session.last_exec_ms == std::numeric_limits<int64_t>::min() ||
      now_ms - session.last_exec_ms > kCutsceneSessionResetMs) {
    session = CutsceneSession();
    session.function = function;
    session.start_ms = now_ms;
  }
  session.last_exec_ms = now_ms;
  // The arguments, for re-issuing the call.
  uint64_t saved_r[32];
  double saved_f[32];
  std::memcpy(saved_r, ppc_context->r, sizeof(saved_r));
  std::memcpy(saved_f, ppc_context->f, sizeof(saved_f));
  CallOriginal(ppc_context, kernel_state, function);
  ++session.ticks_issued;
  // The first tick of the session corresponds to its start.
  int64_t expected = 1 + (now_ms - session.start_ms) * 30 / 1000;
  int64_t deficit = expected - session.ticks_issued;
  if (deficit >= 2) {
    int64_t extras = std::min(deficit, kCutsceneMaxExtraTicks);
    for (int64_t i = 0; i < extras; ++i) {
      std::memcpy(ppc_context->r, saved_r, sizeof(saved_r));
      std::memcpy(ppc_context->f, saved_f, sizeof(saved_f));
      CallOriginal(ppc_context, kernel_state, function);
      ++session.ticks_issued;
    }
    AC6_FX_LOG_ONCE("AC6 cutscene resync: caught up the cutscene timeline");
  }
}

void CinematicDdHook(cpu::ppc::PPCContext* ppc_context,
                     KernelState* kernel_state) {
  CinematicHook(ppc_context, kernel_state, g_cinematic_dd.load());
}

void CinematicEmHook(cpu::ppc::PPCContext* ppc_context,
                     KernelState* kernel_state) {
  CinematicHook(ppc_context, kernel_state, g_cinematic_em.load());
}

// ac6_skip_intro: CModeTaskStartUp's update. Its state (task + 0xC) goes 0
// (waiting for the boot data to load, then starting the logo layout) -> 1
// (playing the logos) -> 2 (a 3-frame countdown, then the switch to the next
// mode, which the task's Enter has already chosen). Once the logos have run
// for one frame, jump straight to state 2.
void StartUpUpdateHook(cpu::ppc::PPCContext* ppc_context,
                       KernelState* kernel_state) {
  Memory* memory = kernel_state->memory();
  uint32_t task = uint32_t(ppc_context->r[3]);
  uint32_t state_before = task ? LoadGuestU32(memory, task + 0xC) : 0;
  CallOriginal(ppc_context, kernel_state, g_startup_update.load());
  if (task && state_before == 1 && LoadGuestU32(memory, task + 0xC) == 1) {
    StoreGuestU32(memory, task + 0xC, 2);
    AC6_FX_LOG_ONCE("ac6_skip_intro: skipped the boot logos");
  }
}

// ac6_effect_mode_fix (from AC6Recomp): the effect update and draw are two
// jobs on the game's worker pool, both dispatched through the same virtual
// method and told apart only by a mode word shared by both, at
// [manager + 0xA1E84], which the submitter writes right before submitting.
// The console's fixed core assignment kept the two jobs apart; here, a host
// stall can let the second write land before the first job reads it, both
// jobs draw, the update is skipped, and the effects and clouds are drawn
// twice for a frame. Snapshot the mode at submit time, and dispatch from the
// snapshot, matched by the (job, argument) pair.
constexpr uint32_t kEffectModeOffset = 0xA1E84;

struct EffectModeEntry {
  uint32_t job = 0;
  uint32_t arg = 0;
  uint32_t mode = 0;
  bool used = true;
};

std::mutex g_effect_mode_mutex;
EffectModeEntry g_effect_modes[16];
uint32_t g_effect_mode_next = 0;

bool IsEffectManagerJob(Memory* memory, uint32_t job) {
  if (job < 0x82000000u || job >= 0xC0000000u) {
    return false;
  }
  uint32_t vtable = LoadGuestU32(memory, job);
  if (vtable < 0x82000000u || vtable >= 0x82A00000u) {
    return false;
  }
  uint32_t dispatch = LoadGuestU32(memory, vtable + 4);
  return dispatch == g_effect_dispatch.load() ||
         dispatch == g_effect_dispatch_stub.load();
}

// Worker pool Submit(tag = r3, thread = r4, job = r5, arg = r6).
void EffectSubmitHook(cpu::ppc::PPCContext* ppc_context,
                      KernelState* kernel_state) {
  Memory* memory = kernel_state->memory();
  uint32_t job = uint32_t(ppc_context->r[5]);
  if (IsEffectManagerJob(memory, job)) {
    uint32_t mode = LoadGuestU32(memory, job + kEffectModeOffset);
    std::lock_guard<std::mutex> lock(g_effect_mode_mutex);
    EffectModeEntry& entry = g_effect_modes[g_effect_mode_next];
    entry.job = job;
    entry.arg = uint32_t(ppc_context->r[6]);
    entry.mode = mode;
    entry.used = false;
    g_effect_mode_next = (g_effect_mode_next + 1) & 15;
  }
  CallOriginal(ppc_context, kernel_state, g_effect_submit.load());
}

// Effect manager vtable[+4](this = r3, arg = r4, which is also the time step
// as a float).
void EffectDispatchHook(cpu::ppc::PPCContext* ppc_context,
                        KernelState* kernel_state) {
  Memory* memory = kernel_state->memory();
  uint32_t self = uint32_t(ppc_context->r[3]);
  uint32_t arg = uint32_t(ppc_context->r[4]);
  bool found = false;
  uint32_t mode = 0;
  {
    std::lock_guard<std::mutex> lock(g_effect_mode_mutex);
    // Newest first, so a repeated (job, arg) resolves to the latest submit.
    for (uint32_t i = 0; i < 16 && !found; ++i) {
      EffectModeEntry& entry =
          g_effect_modes[(g_effect_mode_next - 1 - i) & 15];
      if (!entry.used && entry.job == self && entry.arg == arg) {
        mode = entry.mode;
        entry.used = true;
        found = true;
      }
    }
  }
  if (!found) {
    CallOriginal(ppc_context, kernel_state, g_effect_dispatch.load());
    return;
  }
  AC6_FX_LOG_ONCE(
      "AC6 effect mode fix: dispatching effect jobs from the submitted mode");
  if (mode >= 3) {
    // The original returns without dispatching.
    return;
  }
  if (mode == 2) {
    // Draw: vtable[+0x100](this, arg).
    uint32_t vtable = LoadGuestU32(memory, self);
    CallOriginal(ppc_context, kernel_state,
                 LoadGuestU32(memory, vtable + 0x100));
    return;
  }
  // Update: f1 = the time step.
  float time_step;
  std::memcpy(&time_step, &arg, sizeof(time_step));
  ppc_context->f[1] = double(time_step);
  CallOriginal(ppc_context, kernel_state,
               mode == 0 ? g_effect_update_0.load() : g_effect_update_1.load());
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
  bool cinematic = cvars::ac6_dynamic_vblank || cvars::ac6_cutscene_resync;
  bool effect_mode = cvars::ac6_effect_mode_fix;
  bool skip_intro = cvars::ac6_skip_intro;
  if ((!fullres_effects && !cinematic && !effect_mode && !skip_intro) ||
      title_id != kAc6TitleId || !xex_module) {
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
  g_effect_submit = version->effect_submit;
  g_effect_dispatch = version->effect_dispatch;
  g_effect_update_0 = version->effect_update_0;
  g_effect_update_1 = version->effect_update_1;
  g_startup_update = version->startup_update;
  uint32_t viewport_stub = version->stubs;
  uint32_t view_object_1_stub = version->stubs + kStubSize;
  uint32_t view_object_2_stub = version->stubs + kStubSize * 2;
  uint32_t cinematic_dd_stub = version->stubs + kStubSize * 3;
  uint32_t cinematic_em_stub = version->stubs + kStubSize * 4;
  uint32_t effect_submit_stub = version->stubs + kStubSize * 5;
  uint32_t effect_dispatch_stub = version->stubs + kStubSize * 6;
  uint32_t startup_update_stub = version->stubs + kStubSize * 7;
  g_effect_dispatch_stub = effect_dispatch_stub;
  bool stubs_installed = true;
  if (fullres_effects) {
    stubs_installed =
        stubs_installed &&
        InstallStub(memory, xex_module, viewport_stub, ViewportHook) &&
        InstallStub(memory, xex_module, view_object_1_stub, ViewObject1Hook) &&
        InstallStub(memory, xex_module, view_object_2_stub, ViewObject2Hook);
  }
  if (effect_mode) {
    stubs_installed =
        stubs_installed &&
        InstallStub(memory, xex_module, effect_submit_stub, EffectSubmitHook) &&
        InstallStub(memory, xex_module, effect_dispatch_stub,
                    EffectDispatchHook);
  }
  if (skip_intro) {
    stubs_installed =
        stubs_installed &&
        InstallStub(memory, xex_module, startup_update_stub, StartUpUpdateHook);
  }
  if (cinematic) {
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
    bool enabled = false;
    switch (site.feature) {
      case Feature::kFullresEffects:
        enabled = fullres_effects;
        break;
      case Feature::kCinematic:
        enabled = cinematic;
        break;
      case Feature::kEffectMode:
        enabled = effect_mode;
        break;
      case Feature::kSkipIntro:
        enabled = skip_intro;
        break;
    }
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
      case SiteKind::kPtrEffectDispatchStub:
        PatchGuestU32(memory, site.address, effect_dispatch_stub);
        break;
      case SiteKind::kPtrStartUpUpdateStub:
        PatchGuestU32(memory, site.address, startup_update_stub);
        break;
    }
  }
  if (effect_mode) {
    // Redirect every call to the worker pool Submit.
    uint32_t submit_calls = 0;
    for (uint32_t address = version->text_start; address < version->text_end;
         address += 4) {
      if (LoadGuestU32(memory, address) ==
          EncodeBl(address, version->effect_submit)) {
        PatchGuestU32(memory, address, EncodeBl(address, effect_submit_stub));
        ++submit_calls;
      }
    }
    XELOGI("AC6 effect mode fix: {} worker pool submit calls hooked",
           submit_calls);
  }
  XELOGI(
      "AC6 patches: applied to the {} executable (full-res effects: {}, "
      "cutscene hooks: {}, effect mode fix: {}, skip intro: {})",
      version->name, fullres_effects, cinematic, effect_mode, skip_intro);
}

}  // namespace kernel
}  // namespace xe
