/*
 * Copyright (C) 2025 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

//
// A2DP constants for LHDCV5 codec
//

#pragma once

#ifndef A2DP_LHDC_COMMON_CONSTANTS_DEFINED
#define A2DP_LHDC_COMMON_CONSTANTS_DEFINED

#define A2DP_LHDC_VENDOR_CMD_MASK 0xC000
#define A2DP_LHDC_VENDOR_FEATURE_MASK 0xFF000000

// Length of the LHDC Media Payload header
#define A2DP_LHDC_MPL_HDR_LEN 2
#define A2DP_LHDC_HDR_NUM_SHIFT 2

// LHDC Quality Mode Index
#define A2DP_LHDC_QUALITY_MAGIC_NUM 0x8000

// LHDC Peer Max/Min Target Bitrate
#define A2DP_LHDC_PEER_MAX_BITRATE_MASK (0xF00)
#define A2DP_LHDC_PEER_MIN_BITRATE_MASK (0xF0000)

/* LHDC quality supporting bit rate (shared codec_specific_1 indices) */
#define A2DP_LHDC_QUALITY_MASK 0xFF
#define A2DP_LHDC_QUALITY_ABR 9    // ABR mode
#define A2DP_LHDC_QUALITY_HIGH1 8  // 1000 (supported in LHDCV5+)
#define A2DP_LHDC_QUALITY_HIGH 7   // 900
#define A2DP_LHDC_QUALITY_MID 6    // 500
#define A2DP_LHDC_QUALITY_LOW 5    // 400
#define A2DP_LHDC_QUALITY_LOW4 4   // 320
#define A2DP_LHDC_QUALITY_LOW3 3   // 256
#define A2DP_LHDC_QUALITY_LOW2 2   // 192
#define A2DP_LHDC_QUALITY_LOW1 1   // 128(LHDCV3) / 160(LHDCV5)
#define A2DP_LHDC_QUALITY_LOW0 0   // 64

/* bitmap for A2DP codec config selecting */
#define A2DP_LHDC_TO_A2DP_CODEC_CONFIG_ 0x1ULL      // codec_config_
#define A2DP_LHDC_TO_A2DP_CODEC_CAP_ 0x2ULL         // codec_capability_
#define A2DP_LHDC_TO_A2DP_CODEC_LOCAL_CAP_ 0x4ULL   // codec_local_capability_
#define A2DP_LHDC_TO_A2DP_CODEC_SELECT_CAP_ 0x8ULL  // codec_selectable_capability_
#define A2DP_LHDC_TO_A2DP_CODEC_USER_ 0x10ULL       // codec_user_config_
#define A2DP_LHDC_TO_A2DP_CODEC_AUDIO_ 0x20ULL      // codec_audio_config_

// Vendor ID: A2DP_LHDC_VENDOR_ID (0x0000053a)
#define A2DP_LHDC_VENDOR_ID 0x053A

#endif  // A2DP_LHDC_COMMON_CONSTANTS_DEFINED

////////////////////////////////////////////////////////////////////
// LHDCV5 codec info (capabilities) format:
// Total Length: A2DP_LHDCV5_CODEC_LEN + 1(losc)
//  --------------------------------------------------------------------------------------
//  H0   |    H1     |    H2     |  P0-P3   | P4-P5   |
//  losc | mediaType | codecType | vendorId | codecId |
//  --------------------------------------------------------------------------------------
//  P6[5:0]     |
//  Sample Rate |
//  --------------------------------------------------------------------------------------
//  P7[7:6]     | P7[5:4]     | P7[2:0]   |
//  Min BitRate | Max BitRate | Bit Depth |
//  --------------------------------------------------------------------------------------
//  P8[4]       | P8[3:0]        |
//  FrameLen5ms | Version Number |
//  --------------------------------------------------------------------------------------
//  P9[7]         | P9[6]       | P9[5]         | P9[4]         | P9[2] | P9[1] | P9[0] |
//  Lossless48K   | Low Latency | Lossless24Bit | Lossless96K   | Meta  | JAS   | 3DAR  |
//  --------------------------------------------------------------------------------------
//  P10[7]         |
//  LosslessRaw48K |
//  --------------------------------------------------------------------------------------

#define A2DP_LHDCV5_CODEC_LEN 13

// P4-P5 Vendor Specific Codec ID: A2DP_LHDCV5_CODEC_ID (0x4C35)
#define A2DP_LHDCV5_CODEC_ID 0x4C35
// P6[5:0] Sampling Frequency
#define A2DP_LHDCV5_SAMPLING_FREQ_MASK (0x35)
#define A2DP_LHDCV5_SAMPLING_FREQ_44100 (0x20)
#define A2DP_LHDCV5_SAMPLING_FREQ_48000 (0x10)
#define A2DP_LHDCV5_SAMPLING_FREQ_96000 (0x04)
#define A2DP_LHDCV5_SAMPLING_FREQ_192000 (0x01)
#define A2DP_LHDCV5_SAMPLING_FREQ_NS (0x00)

// P7[2:0] Bit depth
#define A2DP_LHDCV5_BIT_FMT_MASK (0x07)
#define A2DP_LHDCV5_BIT_FMT_16 (0x04)
#define A2DP_LHDCV5_BIT_FMT_24 (0x02)
#define A2DP_LHDCV5_BIT_FMT_32 (0x01)
#define A2DP_LHDCV5_BIT_FMT_NS (0x00)

// P7[5:4] Max Bit Rate Type
#define A2DP_LHDCV5_MAX_BIT_RATE_MASK (0x30)
#define A2DP_LHDCV5_MAX_BIT_RATE_900K (0x30)
#define A2DP_LHDCV5_MAX_BIT_RATE_500K (0x20)
#define A2DP_LHDCV5_MAX_BIT_RATE_400K (0x10)
#define A2DP_LHDCV5_MAX_BIT_RATE_1000K (0x00)  // equivalent to no upper limit

// P7[7:6] Min Bit Rate Type
#define A2DP_LHDCV5_MIN_BIT_RATE_MASK (0xC0)
#define A2DP_LHDCV5_MIN_BIT_RATE_400K (0xC0)
#define A2DP_LHDCV5_MIN_BIT_RATE_256K (0x80)
#define A2DP_LHDCV5_MIN_BIT_RATE_160K (0x40)
#define A2DP_LHDCV5_MIN_BIT_RATE_64K (0x00)  // equivalent to no lower limit

// P8[3:0] Codec SubVersion (bitmap)
#define A2DP_LHDCV5_VERSION_MASK (0x0F)
#define A2DP_LHDCV5_VER_1 (0x01)
#define A2DP_LHDCV5_VER_NS (0x00)

// P8[5:4] Frame Length Type
#define A2DP_LHDCV5_FRAME_LEN_MASK (0x10)
#define A2DP_LHDCV5_FRAME_LEN_5MS (0x10)
#define A2DP_LHDCV5_FRAME_LEN_NS (0x00)

// P9[0] 3DAR, P9[1] JAS, P9[2] Meta, P9[4] Lossless96K, P9[5] Lossless24Bit,
// P9[6] LowLatency, P9[7] Lossless48K
#define A2DP_LHDCV5_FEATURE_MASK (0xC7)
#define A2DP_LHDCV5_FEATURE_LLESS48K (0x80)
#define A2DP_LHDCV5_FEATURE_LL (0x40)
#define A2DP_LHDCV5_FEATURE_LLESS24BIT (0x20)
#define A2DP_LHDCV5_FEATURE_LLESS96K (0x10)
#define A2DP_LHDCV5_FEATURE_META (0x04)
#define A2DP_LHDCV5_FEATURE_JAS (0x02)
#define A2DP_LHDCV5_FEATURE_AR (0x01)

// P10[7] LosslessRaw48K
#define A2DP_LHDCV5_FEATURE_LLESS_RAW (0x80)

// channel mode
#define A2DP_LHDCV5_CHANNEL_MODE_MASK (0x07)
#define A2DP_LHDCV5_CHANNEL_MODE_MONO (0x04)
#define A2DP_LHDCV5_CHANNEL_MODE_DUAL (0x02)
#define A2DP_LHDCV5_CHANNEL_MODE_STEREO (0x01)
#define A2DP_LHDCV5_CHANNEL_MODE_NS (0x00)

#define A2DP_LHDCV5_FEATURE_MAGIC_NUM (0x5C000000)

// feature code
#define LHDCV5_FEATURE_CODE_MASK (0xFF)
#define LHDCV5_FEATURE_CODE_NA (0x00)
#define LHDCV5_FEATURE_CODE_JAS (0x01)
#define LHDCV5_FEATURE_CODE_AR (0x02)
#define LHDCV5_FEATURE_CODE_META (0x03)
#define LHDCV5_FEATURE_CODE_LL (0x08)
#define LHDCV5_FEATURE_CODE_LLESS (0x09)
#define LHDCV5_FEATURE_CODE_LLESS_RAW (0x0A)

// target specific index
#define LHDCV5_FEATURE_ON_A2DP_SPECIFIC_1 (0x00)  // 2-bit:00
#define LHDCV5_FEATURE_ON_A2DP_SPECIFIC_2 (0x40)  // 2-bit:01
#define LHDCV5_FEATURE_ON_A2DP_SPECIFIC_3 (0x80)  // 2-bit:10
#define LHDCV5_FEATURE_ON_A2DP_SPECIFIC_4 (0xC0)  // 2-bit:11

// target bit index on the specific
#define LHDCV5_FEATURE_QM_SPEC_BIT_POS (0x00)
#define LHDCV5_FEATURE_LL_SPEC_BIT_POS (0x00)
#define LHDCV5_FEATURE_JAS_SPEC_BIT_POS (0x00)
#define LHDCV5_FEATURE_AR_SPEC_BIT_POS (0x01)
#define LHDCV5_FEATURE_META_SPEC_BIT_POS (0x02)
#define LHDCV5_FEATURE_LLESS_SPEC_BIT_POS (0x07)
#define LHDCV5_FEATURE_LLESS_RAW_SPEC_BIT_POS (0x08)
#define LHDCV5_FEATURE_MAX_SPEC_BIT_POS (0x19)

#define LHDC_SETUP_A2DP_SPEC(cfg, spec, has, value)                                 \
  do {                                                                              \
    if (spec == LHDCV5_FEATURE_ON_A2DP_SPECIFIC_1)                                  \
      (has) ? (cfg->codec_specific_1 |= value) : (cfg->codec_specific_1 &= ~value); \
    if (spec == LHDCV5_FEATURE_ON_A2DP_SPECIFIC_2)                                  \
      (has) ? (cfg->codec_specific_2 |= value) : (cfg->codec_specific_2 &= ~value); \
    if (spec == LHDCV5_FEATURE_ON_A2DP_SPECIFIC_3)                                  \
      (has) ? (cfg->codec_specific_3 |= value) : (cfg->codec_specific_3 &= ~value); \
    if (spec == LHDCV5_FEATURE_ON_A2DP_SPECIFIC_4)                                  \
      (has) ? (cfg->codec_specific_4 |= value) : (cfg->codec_specific_4 &= ~value); \
  } while (0)

#define LHDCV5_CHECK_IN_A2DP_SPEC(cfg, spec, value)  \
  ({                                                 \
    bool marco_ret = false;                          \
    do {                                             \
      if (spec == LHDCV5_FEATURE_ON_A2DP_SPECIFIC_1) \
        marco_ret = (cfg->codec_specific_1 & value); \
      if (spec == LHDCV5_FEATURE_ON_A2DP_SPECIFIC_2) \
        marco_ret = (cfg->codec_specific_2 & value); \
      if (spec == LHDCV5_FEATURE_ON_A2DP_SPECIFIC_3) \
        marco_ret = (cfg->codec_specific_3 & value); \
      if (spec == LHDCV5_FEATURE_ON_A2DP_SPECIFIC_4) \
        marco_ret = (cfg->codec_specific_4 & value); \
    } while (0);                                     \
    marco_ret;                                       \
  })
