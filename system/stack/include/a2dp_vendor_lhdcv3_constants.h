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
// A2DP constants for LHDCV3 / LHDCV4 codec
//

#pragma once

#ifndef A2DP_LHDC_COMMON_CONSTANTS_DEFINED
#define A2DP_LHDC_COMMON_CONSTANTS_DEFINED

#define A2DP_LHDC_VENDOR_CMD_MASK 0xC000
#define A2DP_LHDC_VENDOR_FEATURE_MASK 0xFF000000

#define A2DP_LHDC_MPL_HDR_LEN 2
#define A2DP_LHDC_HDR_NUM_SHIFT 2

#define A2DP_LHDC_QUALITY_MAGIC_NUM 0x8000

#define A2DP_LHDC_PEER_MAX_BITRATE_MASK (0xF00)
#define A2DP_LHDC_PEER_MIN_BITRATE_MASK (0xF0000)

#define A2DP_LHDC_QUALITY_MASK 0xFF
#define A2DP_LHDC_QUALITY_ABR 9
#define A2DP_LHDC_QUALITY_HIGH1 8
#define A2DP_LHDC_QUALITY_HIGH 7
#define A2DP_LHDC_QUALITY_MID 6
#define A2DP_LHDC_QUALITY_LOW 5
#define A2DP_LHDC_QUALITY_LOW4 4
#define A2DP_LHDC_QUALITY_LOW3 3
#define A2DP_LHDC_QUALITY_LOW2 2
#define A2DP_LHDC_QUALITY_LOW1 1
#define A2DP_LHDC_QUALITY_LOW0 0

#define A2DP_LHDC_TO_A2DP_CODEC_CONFIG_ 0x1ULL
#define A2DP_LHDC_TO_A2DP_CODEC_CAP_ 0x2ULL
#define A2DP_LHDC_TO_A2DP_CODEC_LOCAL_CAP_ 0x4ULL
#define A2DP_LHDC_TO_A2DP_CODEC_SELECT_CAP_ 0x8ULL
#define A2DP_LHDC_TO_A2DP_CODEC_USER_ 0x10ULL
#define A2DP_LHDC_TO_A2DP_CODEC_AUDIO_ 0x20ULL

#define A2DP_LHDC_VENDOR_ID 0x053A

#endif  // A2DP_LHDC_COMMON_CONSTANTS_DEFINED

// LHDCV3 CIE total length: H0 = 11 (H1..H2 + P0..P8)
#define A2DP_LHDCV3_CODEC_LEN 11
#define A2DP_LHDCV3_CODEC_ID 0x4C33

// P6[3:0] Sampling Frequency
#define A2DP_LHDCV3_SAMPLING_FREQ_MASK 0x0F
#define A2DP_LHDCV3_SAMPLING_FREQ_44100 0x08
#define A2DP_LHDCV3_SAMPLING_FREQ_48000 0x04
#define A2DP_LHDCV3_SAMPLING_FREQ_88200 0x02
#define A2DP_LHDCV3_SAMPLING_FREQ_96000 0x01
#define A2DP_LHDCV3_SAMPLING_FREQ_NS 0x00

// P6[5:4] Bits Per Sample
#define A2DP_LHDCV3_BIT_FMT_MASK 0x30
#define A2DP_LHDCV3_BIT_FMT_16 0x20
#define A2DP_LHDCV3_BIT_FMT_24 0x10
#define A2DP_LHDCV3_BIT_FMT_NS 0x00

// P6[7:6] Features
#define A2DP_LHDCV3_FEATURE_AR 0x40
#define A2DP_LHDCV3_FEATURE_JAS 0x80

// P7[3:0] Codec SubVersion
#define A2DP_LHDCV3_VERSION_MASK 0x0F
#define A2DP_LHDCV3_VER_3 0x01
#define A2DP_LHDCV3_VER_4 0x02
#define A2DP_LHDCV3_VER_6 0x04
#define A2DP_LHDCV3_VER_LLAC 0x08
#define A2DP_LHDCV3_VER_NS 0x00

// P7[5:4] Max Target Bit Rate Type
#define A2DP_LHDCV3_MAX_BIT_RATE_MASK 0x30
#define A2DP_LHDCV3_MAX_BIT_RATE_900K 0x00
#define A2DP_LHDCV3_MAX_BIT_RATE_500K 0x20
#define A2DP_LHDCV3_MAX_BIT_RATE_400K 0x10

// P7[7:6] Features
#define A2DP_LHDCV3_FEATURE_LL 0x40
#define A2DP_LHDCV3_FEATURE_LLAC 0x80

// P8[3:0] Channel Split Mode
#define A2DP_LHDCV3_CH_SPLIT_MODE_MASK 0x0F
#define A2DP_LHDCV3_CH_SPLIT_NONE 0x01
#define A2DP_LHDCV3_CH_SPLIT_TWS 0x02
#define A2DP_LHDCV3_CH_SPLIT_TWS_PLUS 0x04

// P8[7:4] Extended Features
#define A2DP_LHDCV3_FEATURE_META 0x10
#define A2DP_LHDCV3_FEATURE_MIN_BR 0x20
#define A2DP_LHDCV3_FEATURE_LARC 0x40
#define A2DP_LHDCV3_FEATURE_LHDCV4 0x80

// liblhdcBT_enc.so internal quality indices (verified via .data.rel.ro)
#define LHDCV3_LIB_QUALITY_LOW0 0
#define LHDCV3_LIB_QUALITY_LOW1 1
#define LHDCV3_LIB_QUALITY_LOW2 2
#define LHDCV3_LIB_QUALITY_LOW3 3
#define LHDCV3_LIB_QUALITY_LOW4 4
#define LHDCV3_LIB_QUALITY_LOW 5
#define LHDCV3_LIB_QUALITY_MID 6
#define LHDCV3_LIB_QUALITY_HIGH 7
#define LHDCV3_LIB_QUALITY_AUTO 8
#define LHDCV3_LIB_QUALITY_RESET_ABR 9

// liblhdcBT_enc.so handle version IDs
#define LHDCV3_LIB_VERSION_V3 1
#define LHDCV3_LIB_VERSION_V4 2
