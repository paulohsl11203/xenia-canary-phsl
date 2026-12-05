/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_GPU_FLAGS_H_
#define XENIA_GPU_GPU_FLAGS_H_
#include "xenia/base/cvar.h"

DECLARE_path(trace_gpu_prefix);
DECLARE_bool(trace_gpu_stream);
DECLARE_string(trace_gpu_frames);

DECLARE_path(dump_shaders);

DECLARE_bool(vsync);

DECLARE_uint64(framerate_limit);

DECLARE_bool(gpu_allow_invalid_fetch_constants);

DECLARE_bool(non_seamless_cube_map);

DECLARE_bool(half_pixel_offset);

DECLARE_string(occlusion_query);

DECLARE_int32(occlusion_query_fake_lower_threshold);

DECLARE_int32(occlusion_query_fake_upper_threshold);

DECLARE_bool(occlusion_query_full_counters);

DECLARE_bool(occlusion_query_viz);

DECLARE_int32(anisotropic_override);

DECLARE_bool(disassemble_pm4);

DECLARE_bool(no_discard_stencil_in_transfer_pipelines);

DECLARE_bool(async_shader_compilation);

DECLARE_bool(gpu_3d_to_2d_texture);

DECLARE_bool(force_depth_clamp);

DECLARE_bool(mulsc_round_toward_zero);

DECLARE_bool(xenos_sample_positions);

DECLARE_bool(texture_point_snap);

DECLARE_bool(ac6_upscale_fixes);

DECLARE_bool(param_gen_integer_guest_position);

DECLARE_bool(param_gen_host_subpixel_restore);

DECLARE_string(ac6_neutralize_deswizzle_hashes);

DECLARE_string(ac6_snap_guest_texel_hashes);

DECLARE_string(ac6_densify_x_fetch_hashes);

DECLARE_string(ac6_densify_y_fetch_hashes);

DECLARE_bool(ac6_scale_texture_weights);

DECLARE_bool(ac6_fullres_effects);

DECLARE_bool(ac6_ground_fix);

DECLARE_bool(ac6_dynamic_vblank);

DECLARE_bool(ac6_fix_water_line);

DECLARE_bool(ac6_flare_drop_quad2);

DECLARE_bool(ac6_effect_mode_fix);

DECLARE_bool(ac6_cutscene_resync);
DECLARE_bool(ac6_skip_intro);

#define XE_GPU_FINE_GRAINED_DRAW_SCOPES 1

#endif  // XENIA_GPU_GPU_FLAGS_H_
