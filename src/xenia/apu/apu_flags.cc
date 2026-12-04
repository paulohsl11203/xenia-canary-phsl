/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/apu/apu_flags.h"

DEFINE_bool(mute, false, "Mutes all audio output.", "APU")

    DEFINE_bool(
        ac6_audio_fixes, false,
        "Ace Combat 6 XMA decoding fixes for the \"new\" decoder, ported "
        "from AC6Recomp: ignore degenerate loops (loop start at or after "
        "the loop end), which otherwise repeat one frame endlessly - a "
        "buzzing / looping sound - and emit silence for frames the decoder "
        "rejects instead of dropping them, keeping multi-stream cutscene "
        "voices in sync. Only enable it for Ace Combat 6.",
        "APU");
