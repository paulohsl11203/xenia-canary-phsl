/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/gpu_flags.h"

DEFINE_path(trace_gpu_prefix, "scratch/gpu/",
            "Prefix path for GPU trace files.", "GPU.Debug");
DEFINE_bool(trace_gpu_stream, false, "Trace all GPU packets.", "GPU.Debug");
DEFINE_string(trace_gpu_frames, "",
              "Comma-separated frame numbers to capture as single frame GPU "
              "traces, the same way as a manual frame trace request, for "
              "example \"300,1200\". Frames are counted by the swaps "
              "before them, and each trace is named after its frame number.",
              "GPU.Debug");

DEFINE_path(
    dump_shaders, "",
    "For shader debugging, path to dump GPU shaders to as they are compiled.",
    "GPU.Debug");

DEFINE_bool(vsync, true, "Enable VSYNC.", "GPU");

DEFINE_uint64(framerate_limit, 0,
              "Maximum frames per second. 0 = Unlimited frames.\n"
              "Defaults to 60, when set to 0, and VSYNC is enabled.",
              "GPU");
UPDATE_from_uint64(framerate_limit, 2024, 8, 31, 20, 60);

DEFINE_bool(
    gpu_allow_invalid_fetch_constants, true,
    "Allow texture and vertex fetch constants with invalid type - generally "
    "unsafe because the constant may contain completely invalid values, but "
    "may be used to bypass fetch constant type errors in certain games until "
    "the real reason why they're invalid is found.",
    "GPU");
DEFINE_bool(
    gpu_allow_invalid_upload_range, false,
    "Allows games to read data from pages that are marked as no access.",
    "GPU");

DEFINE_bool(
    non_seamless_cube_map, true,
    "Disable filtering between cube map faces near edges where possible "
    "(Vulkan with VK_EXT_non_seamless_cube_map) to reproduce the Direct3D 9 "
    "behavior.",
    "GPU.Debug");

// Extremely bright screen borders in 4D5307E6.
// Reading between texels with half-pixel offset in 58410954.
DEFINE_bool(
    half_pixel_offset, true,
    "Enable support of vertex half-pixel offset (D3D9 PA_SU_VTX_CNTL "
    "PIX_CENTER). Generally games are aware of the half-pixel offset, and "
    "having this enabled is the correct behavior (disabling this may "
    "significantly break post-processing in some games), but in certain games "
    "it might have been ignored, resulting in slight blurriness of UI "
    "textures, for instance, when they are read between texels rather than "
    "at texel centers, or the leftmost/topmost pixels may not be fully covered "
    "when MSAA is used with fullscreen passes.",
    "GPU.Debug");

DEFINE_int32(occlusion_query_fake_lower_threshold, 80,
             "Lower end of the fake sample count value written on "
             "EVENT_WRITE_ZPD when real occlusion queries are disabled.\n"
             "-1 writes nothing, resulting in some games that sit and hang.\n"
             "0 means the fake result stays fully occluded.",
             "GPU");
DEFINE_int32(occlusion_query_fake_upper_threshold, 100,
             "Upper end of the fake sample count value written on "
             "EVENT_WRITE_ZPD when real occlusion queries are disabled.\n"
             "Keep this higher than occlusion_query_fake_lower_threshold.\n"
             "Ignored if occlusion_query_fake_lower_threshold is -1.",
             "GPU");

DEFINE_int32(anisotropic_override, -1,
             "Forces anisotropic filtering (AF) for eligible textures.\n"
             "Higher values keep textures sharper at oblique angles at the "
             "cost of GPU bandwidth, though most GPUs handle up to 16x fine.\n"
             "In rare cases, forcing AF can introduce visual artifacts.\n"
             " -1 = No override\n"
             "  0 = Disable anisotropic filtering\n"
             "  1 = Force 1x anisotropic filtering\n"
             "  2 = Force 2x anisotropic filtering\n"
             "  3 = Force 4x anisotropic filtering\n"
             "  4 = Force 8x anisotropic filtering\n"
             "  5 = Force 16x anisotropic filtering",
             "GPU");

DEFINE_bool(no_discard_stencil_in_transfer_pipelines, false,
            "Skip stencil bit discard in render target transfer pipelines. "
            "May improve performance on some GPUs.",
            "GPU.Debug");

DEFINE_bool(gpu_3d_to_2d_texture, true,
            "Handle shaders that sample 3D textures as 2D by creating a 2D "
            "texture from slice 0 of the guest memory.",
            "GPU");

DEFINE_bool(
    async_shader_compilation, true,
    "Compile shaders and create pipelines asynchronously in background "
    "threads. "
    "Eliminates shader compilation stutter but may cause brief rendering "
    "artifacts while pipelines are being created. When disabled, pipelines are "
    "created synchronously which causes stutter but no visual artifacts.",
    "GPU");

DEFINE_bool(
    force_depth_clamp, false,
    "Use host depth clamping instead of near and far plane clipping when "
    "guest clipping is enabled. X/Y/W clipping is unaffected. On Vulkan, "
    "this requires depthClamp support.",
    "GPU");

DEFINE_bool(
    mulsc_round_toward_zero, false,
    "Round mulsc products toward zero instead of to nearest even. This fixes "
    "bad geometry in several Volition Engine titles and possibly others. "
    "This rounding behavior hasn't been confirmed on real hardware, so it's "
    "disabled by default.",
    "GPU");

DEFINE_bool(xenos_sample_positions, false,
            "Rasterize 2x and 4x MSAA render targets at the Xenos sample "
            "positions, like real hardware, if the GPU and driver support it.\n"
            "Only applies to RTV/FBO - ROV/FSI render targets always use Xenos "
            "positions since they safely map coverage and calculate depth "
            "in-shader.",
            "GPU");

DEFINE_bool(texture_point_snap, false,
            "Snap normalized point sampled 2D texture coordinates to texel "
            "centers. Fixes texture seams in titles that use virtual textures, "
            "e.g. idTech 5, but may cause rendering issues in other titles.",
            "GPU");

// Ported from the AC6Recomp project (github.com/sal063/AC6_recomp), which in
// turn derives from Xenia. Fixes for Ace Combat 6: Fires of Liberation at draw
// resolution scales above 1x (Direct3D 12 only). Everything is off by default;
// enable ac6_upscale_fixes in the game-specific config (config/<title ID>
// .config.toml) rather than globally, since the PsParamGen floor changes
// rendering for every shader that uses PsParamGen.
DEFINE_bool(ac6_upscale_fixes, false,
            "Ace Combat 6: fix the mosaic / pixelated textures seen at draw "
            "resolution scale above 1x (deferred restore passes and the manual "
            "texture de-swizzle), and the cutscene depth-of-field striping. "
            "Enables the PsParamGen guest-position floor, the host sub-pixel "
            "restore, and the AC6 shader hash lists below, unless those are "
            "set explicitly. Direct3D 12 only. Only enable it for Ace Combat "
            "6 (in its game-specific config). Requires a restart.",
            "GPU");
DEFINE_bool(param_gen_integer_guest_position, false,
            "At above-1x draw resolution scale, floor the PsParamGen pixel "
            "position to the integer guest-pixel index. Fixes mosaic in passes "
            "doing their own integer pixel-address math. Implied by "
            "ac6_upscale_fixes.",
            "GPU.Debug");
DEFINE_bool(param_gen_host_subpixel_restore, false,
            "With the PsParamGen guest-position floor: re-add the host "
            "sub-pixel offset at the texture fetch so restore passes keep full "
            "scaled detail. Implies param_gen_integer_guest_position. Implied "
            "by ac6_upscale_fixes.",
            "GPU.Debug");
DEFINE_string(ac6_neutralize_deswizzle_hashes, "",
              "Pixel shader token list \"<hash>[:<slot>[+<slot>...]]\": "
              "replace matching fetches' manual EDRAM de-swizzle with the "
              "identity host-texel UV. Empty = AC6 defaults when "
              "ac6_upscale_fixes is on.",
              "GPU.Debug");
DEFINE_string(ac6_snap_guest_texel_hashes, "",
              "Pixel shader token list: snap matching fetches to guest texel "
              "centers at above-1x scale. Empty = AC6 defaults when "
              "ac6_upscale_fixes is on.",
              "GPU.Debug");
DEFINE_string(ac6_densify_x_fetch_hashes, "",
              "Pixel shader token list: densify matching horizontal "
              "separable-filter fetches at above-1x scale so ghost copies "
              "merge. Empty = AC6 defaults when ac6_upscale_fixes is on.",
              "GPU.Debug");
DEFINE_string(ac6_densify_y_fetch_hashes, "",
              "As ac6_densify_x_fetch_hashes, for vertical-axis passes. Empty "
              "= AC6 defaults when ac6_upscale_fixes is on.",
              "GPU.Debug");
DEFINE_bool(ac6_scale_texture_weights, false,
            "Experimental: calculate getWeights texture fetch results in the "
            "host texel space of resolution-scaled textures, as AC6Recomp "
            "does, instead of the guest texel space. Being tested for the "
            "blocky missile fire and smoke in Ace Combat 6 at draw resolution "
            "scale above 1x. Requires draw_resolution_scaled_texture_offsets. "
            "Requires a restart.",
            "GPU");
DEFINE_bool(ac6_fullres_effects, false,
            "Ace Combat 6: draw the clouds, smoke and explosions at the scene "
            "resolution (1280x720 before resolution scaling) instead of the "
            "half resolution the game uses, so they stop looking blocky next "
            "to the world at draw resolution scale above 1x. Changes the game "
            "code - only enable it for Ace Combat 6. Direct3D 12 only. "
            "Requires a restart.",
            "GPU");
DEFINE_bool(ac6_ground_fix, false,
            "Ace Combat 6: fix the black triangles on the ground the way "
            "Canary did before August 2026 (and AC6Recomp does): nudge vertex "
            "fetch indices, and use the host approximate reciprocal / "
            "reciprocal square root without the scalar precision reduction "
            "that replaced the nudge. Direct3D 12 only. Only enable it for "
            "Ace Combat 6 - might cause issues in other titles.",
            "GPU");
DEFINE_bool(ac6_dynamic_vblank, false,
            "Ace Combat 6: with framerate_limit above 60 (to run the game at "
            "60 fps), use the raised rate only during gameplay, and the native "
            "60 Hz in menus, movies, in-engine cutscenes and mission briefings "
            "/ debriefings, so they play at the right speed instead of too "
            "fast. Direct3D 12 only. Only enable it for Ace Combat 6.",
            "GPU");
DEFINE_bool(ac6_fix_water_line, false,
            "Ace Combat 6: fix the lines across open water seen at a grazing "
            "angle, by computing the ocean texture gradients where they are "
            "well-defined (from AC6Recomp). Direct3D 12 only. Experimental.",
            "GPU");
DEFINE_bool(ac6_flare_drop_quad2, false,
            "Ace Combat 6: fix the faint rectangle around the sun by culling "
            "the lens flare's spurious second billboard (from AC6Recomp). "
            "Direct3D 12 only. Experimental.",
            "GPU");
DEFINE_bool(
    ac6_effect_mode_fix, false,
    "Ace Combat 6: fix the one-frame flicker of the clouds, afterburner "
    "and light sprites under CPU load, by giving each effect job the "
    "mode it was submitted with (from AC6Recomp). Experimental.",
    "GPU");
DEFINE_bool(ac6_cutscene_resync, false,
            "Ace Combat 6: keep in-engine cutscenes locked to their audio "
            "after a hitch, by letting the cutscene timeline catch up (a "
            "bounded frame skip, from AC6Recomp). Experimental.",
            "GPU");
DEFINE_bool(ac6_skip_intro, false,
            "Ace Combat 6: after the logos, go straight to the \"Press "
            "Start\" title screen instead of playing the opening movie. The "
            "movie still plays if the title screen is left idle. "
            "Experimental.",
            "GPU");
