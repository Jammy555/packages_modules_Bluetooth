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

#define LOG_TAG "bluetooth-a2dp"

#include "a2dp_vendor_lhdcv3.h"

#include <bluetooth/log.h>
#include <string.h>

#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <sstream>
#include <string>

#include "a2dp_api.h"
#include "a2dp_codec_api.h"
#include "a2dp_constants.h"
#include "a2dp_vendor_lhdcv3_constants.h"
#include "a2dp_vendor_lhdcv3_encoder.h"
#include "avdt_api.h"
#include "internal_include/bt_trace.h"
#include "osi/include/osi.h"
#include "osi/include/properties.h"
#include "stack/include/bt_hdr.h"

using namespace bluetooth;

typedef struct {
  uint32_t vendorId;
  uint16_t codecId;
  uint8_t sampleRate;
  btav_a2dp_codec_bits_per_sample_t bits_per_sample;
  uint8_t chSplitMode;
  uint8_t version;
  uint8_t maxTargetBitrate;
  bool hasFeatureLL;
  bool hasFeatureAR;
  bool hasFeatureJAS;
  bool hasFeatureLLAC;
  bool hasFeatureMETA;
  bool hasFeatureMinBitrate;
  bool hasFeatureLARC;
  bool hasFeatureLHDCV4;
} tA2DP_LHDCV3_CIE;

static const tA2DP_LHDCV3_CIE a2dp_lhdcv3_source_caps = {
        .vendorId = A2DP_LHDC_VENDOR_ID,
        .codecId = A2DP_LHDCV3_CODEC_ID,
        .sampleRate = A2DP_LHDCV3_SAMPLING_FREQ_44100 | A2DP_LHDCV3_SAMPLING_FREQ_48000 |
                      A2DP_LHDCV3_SAMPLING_FREQ_96000,
        .bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16 | BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24,
        .chSplitMode = A2DP_LHDCV3_CH_SPLIT_NONE | A2DP_LHDCV3_CH_SPLIT_TWS,
        .version = A2DP_LHDCV3_VER_3 | A2DP_LHDCV3_VER_4 | A2DP_LHDCV3_VER_LLAC,
        .maxTargetBitrate = A2DP_LHDCV3_MAX_BIT_RATE_900K,
        .hasFeatureLL = true,
        .hasFeatureAR = false,
        .hasFeatureJAS = false,
        .hasFeatureLLAC = false,
        .hasFeatureMETA = true,
        .hasFeatureMinBitrate = true,
        .hasFeatureLARC = false,
        .hasFeatureLHDCV4 = true,
};

static const tA2DP_LHDCV3_CIE a2dp_lhdcv3_source_default_caps = {
        .vendorId = A2DP_LHDC_VENDOR_ID,
        .codecId = A2DP_LHDCV3_CODEC_ID,
        .sampleRate = A2DP_LHDCV3_SAMPLING_FREQ_48000,
        .bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24,
        .chSplitMode = A2DP_LHDCV3_CH_SPLIT_NONE,
        .version = A2DP_LHDCV3_VER_3 | A2DP_LHDCV3_VER_4,
        .maxTargetBitrate = A2DP_LHDCV3_MAX_BIT_RATE_900K,
        .hasFeatureLL = true,
        .hasFeatureAR = false,
        .hasFeatureJAS = false,
        .hasFeatureLLAC = false,
        .hasFeatureMETA = false,
        .hasFeatureMinBitrate = true,
        .hasFeatureLARC = false,
        .hasFeatureLHDCV4 = true,
};

static const tA2DP_ENCODER_INTERFACE a2dp_encoder_interface_lhdcv3 = {
        a2dp_vendor_lhdcv3_encoder_init,
        a2dp_vendor_lhdcv3_encoder_cleanup,
        a2dp_vendor_lhdcv3_feeding_reset,
        a2dp_vendor_lhdcv3_feeding_flush,
        a2dp_vendor_lhdcv3_get_encoder_interval_ms,
        a2dp_vendor_lhdcv3_get_effective_frame_size,
        a2dp_vendor_lhdcv3_send_frames,
        a2dp_vendor_lhdcv3_set_transmit_queue_length,
        a2dp_vendor_lhdcv3_encoder_select_slot,
};

static tA2DP_STATUS A2DP_BuildInfoLhdcV3(uint8_t media_type, const tA2DP_LHDCV3_CIE* p_ie,
                                         uint8_t* p_result) {
  uint8_t para = 0;

  if (p_ie == nullptr || p_result == nullptr) {
    return A2DP_INVALID_CODEC_PARAMETER;
  }

  *p_result++ = A2DP_LHDCV3_CODEC_LEN;   // H0 = 11
  *p_result++ = (media_type << 4);       // H1
  *p_result++ = A2DP_MEDIA_CT_NON_A2DP;  // H2

  *p_result++ = (uint8_t)(p_ie->vendorId & 0x000000FF);
  *p_result++ = (uint8_t)((p_ie->vendorId & 0x0000FF00) >> 8);
  *p_result++ = (uint8_t)((p_ie->vendorId & 0x00FF0000) >> 16);
  *p_result++ = (uint8_t)((p_ie->vendorId & 0xFF000000) >> 24);
  *p_result++ = (uint8_t)(p_ie->codecId & 0x00FF);
  *p_result++ = (uint8_t)((p_ie->codecId & 0xFF00) >> 8);

  // P6: [3:0] sampleRate, [5:4] bitsPerSample (0x20=16, 0x10=24), [6] AR, [7] JAS
  para = p_ie->sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_MASK;
  if (para == A2DP_LHDCV3_SAMPLING_FREQ_NS) {
    return A2DP_INVALID_CODEC_PARAMETER;
  }
  if (p_ie->bits_per_sample & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16) {
    para |= A2DP_LHDCV3_BIT_FMT_16;
  }
  if (p_ie->bits_per_sample & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24) {
    para |= A2DP_LHDCV3_BIT_FMT_24;
  }
  if ((para & A2DP_LHDCV3_BIT_FMT_MASK) == A2DP_LHDCV3_BIT_FMT_NS) {
    return A2DP_INVALID_CODEC_PARAMETER;
  }
  if (p_ie->hasFeatureAR) {
    para |= A2DP_LHDCV3_FEATURE_AR;
  }
  if (p_ie->hasFeatureJAS) {
    para |= A2DP_LHDCV3_FEATURE_JAS;
  }
  *p_result++ = para;

  // P7: [3:0] version, [5:4] maxTargetBitrate, [6] LL, [7] LLAC
  para = (p_ie->version & A2DP_LHDCV3_VERSION_MASK);
  if (para == A2DP_LHDCV3_VER_NS) {
    return A2DP_INVALID_CODEC_PARAMETER;
  }
  para |= (p_ie->maxTargetBitrate & A2DP_LHDCV3_MAX_BIT_RATE_MASK);
  if (p_ie->hasFeatureLL) {
    para |= A2DP_LHDCV3_FEATURE_LL;
  }
  if (p_ie->hasFeatureLLAC) {
    para |= A2DP_LHDCV3_FEATURE_LLAC;
  }
  *p_result++ = para;

  // P8: [3:0] chSplitMode, [4] META, [5] minBitrate, [6] LARC, [7] LHDCV4
  para = (p_ie->chSplitMode & A2DP_LHDCV3_CH_SPLIT_MODE_MASK);
  if (p_ie->hasFeatureMETA) {
    para |= A2DP_LHDCV3_FEATURE_META;
  }
  if (p_ie->hasFeatureMinBitrate) {
    para |= A2DP_LHDCV3_FEATURE_MIN_BR;
  }
  if (p_ie->hasFeatureLARC) {
    para |= A2DP_LHDCV3_FEATURE_LARC;
  }
  if (p_ie->hasFeatureLHDCV4) {
    para |= A2DP_LHDCV3_FEATURE_LHDCV4;
  }
  *p_result++ = para;

  return A2DP_SUCCESS;
}

static tA2DP_STATUS A2DP_ParseInfoLhdcV3(tA2DP_LHDCV3_CIE* p_ie, const uint8_t* p_codec_info,
                                         bool is_capability) {
  uint8_t losc;
  uint8_t media_type;
  tA2DP_CODEC_TYPE codec_type;

  if (p_ie == nullptr || p_codec_info == nullptr) {
    return A2DP_INVALID_CODEC_PARAMETER;
  }

  losc = *p_codec_info++;
  if (losc != A2DP_LHDCV3_CODEC_LEN) {
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }

  media_type = (*p_codec_info++) >> 4;
  codec_type = static_cast<tA2DP_CODEC_TYPE>(*p_codec_info++);
  if (media_type != AVDT_MEDIA_TYPE_AUDIO || codec_type != A2DP_MEDIA_CT_NON_A2DP) {
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }

  p_ie->vendorId = (*p_codec_info & 0x000000FF) | (*(p_codec_info + 1) << 8 & 0x0000FF00) |
                   (*(p_codec_info + 2) << 16 & 0x00FF0000) |
                   (*(p_codec_info + 3) << 24 & 0xFF000000);
  p_codec_info += 4;
  p_ie->codecId = (*p_codec_info & 0x00FF) | (*(p_codec_info + 1) << 8 & 0xFF00);
  p_codec_info += 2;
  if (p_ie->vendorId != A2DP_LHDC_VENDOR_ID || p_ie->codecId != A2DP_LHDCV3_CODEC_ID) {
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }

  // P6
  uint8_t p6 = *p_codec_info++;
  p_ie->sampleRate = p6 & A2DP_LHDCV3_SAMPLING_FREQ_MASK;
  if ((p6 & A2DP_LHDCV3_BIT_FMT_MASK) == 0) {
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }
  p_ie->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE;
  if (p6 & A2DP_LHDCV3_BIT_FMT_24) {
    p_ie->bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
  }
  if (p6 & A2DP_LHDCV3_BIT_FMT_16) {
    p_ie->bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
  }
  p_ie->hasFeatureAR = (p6 & A2DP_LHDCV3_FEATURE_AR) != 0;
  p_ie->hasFeatureJAS = (p6 & A2DP_LHDCV3_FEATURE_JAS) != 0;

  // P7
  uint8_t p7 = *p_codec_info++;
  p_ie->version = p7 & A2DP_LHDCV3_VERSION_MASK;
  p_ie->maxTargetBitrate = p7 & A2DP_LHDCV3_MAX_BIT_RATE_MASK;
  p_ie->hasFeatureLL = (p7 & A2DP_LHDCV3_FEATURE_LL) != 0;
  p_ie->hasFeatureLLAC = (p7 & A2DP_LHDCV3_FEATURE_LLAC) != 0;

  // P8
  uint8_t p8 = *p_codec_info++;
  p_ie->chSplitMode = p8 & A2DP_LHDCV3_CH_SPLIT_MODE_MASK;
  p_ie->hasFeatureMETA = (p8 & A2DP_LHDCV3_FEATURE_META) != 0;
  p_ie->hasFeatureMinBitrate = (p8 & A2DP_LHDCV3_FEATURE_MIN_BR) != 0;
  p_ie->hasFeatureLARC = (p8 & A2DP_LHDCV3_FEATURE_LARC) != 0;
  p_ie->hasFeatureLHDCV4 = (p8 & A2DP_LHDCV3_FEATURE_LHDCV4) != 0;

  if (!is_capability && (p_ie->sampleRate == A2DP_LHDCV3_SAMPLING_FREQ_NS ||
                          p_ie->version == A2DP_LHDCV3_VER_NS)) {
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }

  return A2DP_SUCCESS;
}

bool A2DP_IsCodecValidLhdcV3(const uint8_t* p_codec_info) {
  tA2DP_LHDCV3_CIE cfg_cie;
  return (A2DP_ParseInfoLhdcV3(&cfg_cie, p_codec_info, false) == A2DP_SUCCESS) ||
         (A2DP_ParseInfoLhdcV3(&cfg_cie, p_codec_info, true) == A2DP_SUCCESS);
}

bool A2DP_VendorUsesRtpHeaderLhdcV3(UNUSED_ATTR bool content_protection_enabled,
                                    UNUSED_ATTR const uint8_t* p_codec_info) {
  return true;
}

const char* A2DP_VendorCodecNameLhdcV3(UNUSED_ATTR const uint8_t* p_codec_info) {
  return "LHDC V3";
}

const char* A2DP_VendorCodecIndexStrLhdcV3(void) { return "LHDC V3"; }

btav_a2dp_codec_index_t A2DP_VendorSourceCodecIndexLhdcV3(UNUSED_ATTR const uint8_t* p_codec_info) {
  return BTAV_A2DP_CODEC_INDEX_SOURCE_LHDCV3;
}

bool A2DP_VendorCodecTypeEqualsLhdcV3(const uint8_t* p_codec_info_a,
                                      const uint8_t* p_codec_info_b) {
  tA2DP_LHDCV3_CIE cie_a;
  tA2DP_LHDCV3_CIE cie_b;
  if (p_codec_info_a == nullptr || p_codec_info_b == nullptr) {
    return false;
  }
  return (A2DP_ParseInfoLhdcV3(&cie_a, p_codec_info_a, true) == A2DP_SUCCESS) &&
         (A2DP_ParseInfoLhdcV3(&cie_b, p_codec_info_b, true) == A2DP_SUCCESS);
}

bool A2DP_VendorCodecEqualsLhdcV3(const uint8_t* p_codec_info_a, const uint8_t* p_codec_info_b) {
  tA2DP_LHDCV3_CIE cie_a;
  tA2DP_LHDCV3_CIE cie_b;
  if (p_codec_info_a == nullptr || p_codec_info_b == nullptr) {
    return false;
  }
  if (A2DP_ParseInfoLhdcV3(&cie_a, p_codec_info_a, true) != A2DP_SUCCESS ||
      A2DP_ParseInfoLhdcV3(&cie_b, p_codec_info_b, true) != A2DP_SUCCESS) {
    return false;
  }
  return (cie_a.sampleRate == cie_b.sampleRate) &&
         (cie_a.bits_per_sample == cie_b.bits_per_sample) &&
         (cie_a.chSplitMode == cie_b.chSplitMode) &&
         (cie_a.hasFeatureLL == cie_b.hasFeatureLL) &&
         (cie_a.hasFeatureLHDCV4 == cie_b.hasFeatureLHDCV4);
}

int A2DP_VendorGetBitRateLhdcV3(const uint8_t* p_codec_info) {
  tA2DP_LHDCV3_CIE cie;
  if (p_codec_info == nullptr ||
      A2DP_ParseInfoLhdcV3(&cie, p_codec_info, false) != A2DP_SUCCESS) {
    return -1;
  }
  switch (cie.maxTargetBitrate) {
    case A2DP_LHDCV3_MAX_BIT_RATE_900K:
      return 900000;
    case A2DP_LHDCV3_MAX_BIT_RATE_500K:
      return 500000;
    case A2DP_LHDCV3_MAX_BIT_RATE_400K:
      return 400000;
    default:
      return 400000;
  }
}

int A2DP_VendorGetTrackSampleRateLhdcV3(const uint8_t* p_codec_info) {
  tA2DP_LHDCV3_CIE cie;
  if (p_codec_info == nullptr ||
      A2DP_ParseInfoLhdcV3(&cie, p_codec_info, false) != A2DP_SUCCESS) {
    return -1;
  }
  switch (cie.sampleRate) {
    case A2DP_LHDCV3_SAMPLING_FREQ_44100:
      return 44100;
    case A2DP_LHDCV3_SAMPLING_FREQ_48000:
      return 48000;
    case A2DP_LHDCV3_SAMPLING_FREQ_88200:
      return 88200;
    case A2DP_LHDCV3_SAMPLING_FREQ_96000:
      return 96000;
    default:
      return -1;
  }
}

int A2DP_VendorGetTrackBitsPerSampleLhdcV3(const uint8_t* p_codec_info) {
  tA2DP_LHDCV3_CIE cie;
  if (p_codec_info == nullptr ||
      A2DP_ParseInfoLhdcV3(&cie, p_codec_info, false) != A2DP_SUCCESS) {
    return -1;
  }
  switch (cie.bits_per_sample) {
    case BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16:
      return 16;
    case BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24:
      return 24;
    default:
      return -1;
  }
}

int A2DP_VendorGetTrackChannelCountLhdcV3(const uint8_t* p_codec_info) {
  tA2DP_LHDCV3_CIE cie;
  if (p_codec_info == nullptr ||
      A2DP_ParseInfoLhdcV3(&cie, p_codec_info, false) != A2DP_SUCCESS) {
    return -1;
  }
  return 2;
}

int A2DP_VendorGetChannelModeCodeLhdcV3(const uint8_t* p_codec_info) {
  tA2DP_LHDCV3_CIE cie;
  if (p_codec_info == nullptr ||
      A2DP_ParseInfoLhdcV3(&cie, p_codec_info, false) != A2DP_SUCCESS) {
    return -1;
  }
  return A2DP_LHDCV3_CH_SPLIT_NONE;
}

bool A2DP_VendorGetPacketTimestampLhdcV3(UNUSED_ATTR const uint8_t* p_codec_info,
                                         const uint8_t* p_data, uint32_t* p_timestamp) {
  if (p_codec_info == nullptr || p_data == nullptr || p_timestamp == nullptr) {
    return false;
  }
  *p_timestamp = *(const uint32_t*)p_data;
  return true;
}

bool A2DP_VendorBuildCodecHeaderLhdcV3(UNUSED_ATTR const uint8_t* p_codec_info, BT_HDR* p_buf,
                                       uint16_t frames_per_packet) {
  if (p_codec_info == nullptr || p_buf == nullptr) {
    return false;
  }
  p_buf->offset -= A2DP_LHDC_MPL_HDR_LEN;
  uint8_t* p = (uint8_t*)(p_buf + 1) + p_buf->offset;
  p_buf->len += A2DP_LHDC_MPL_HDR_LEN;
  p[0] = (uint8_t)(frames_per_packet & 0xff);
  p[1] = (uint8_t)((frames_per_packet >> 8) & 0xff);
  return true;
}

std::string A2DP_VendorCodecInfoStringLhdcV3(const uint8_t* p_codec_info) {
  std::stringstream res;
  std::string field;
  tA2DP_LHDCV3_CIE cie;

  if (p_codec_info == nullptr) {
    return "A2DP_VendorCodecInfoStringLhdcV3 nullptr";
  }

  tA2DP_STATUS st = A2DP_ParseInfoLhdcV3(&cie, p_codec_info, true);
  if (st != A2DP_SUCCESS) {
    return std::format("A2DP_ParseInfoLhdcV3 fail: 0x{:x}", st);
  }

  res << "\tname: LHDC V3\n";
  field.clear();
  AppendField(&field, cie.sampleRate == A2DP_LHDCV3_SAMPLING_FREQ_NS, "NONE");
  AppendField(&field, cie.sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_44100, "44100");
  AppendField(&field, cie.sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_48000, "48000");
  AppendField(&field, cie.sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_96000, "96000");
  res << std::format("\tsamp_freq: {} (0x{:x})\n", field, cie.sampleRate);

  field.clear();
  AppendField(&field, cie.bits_per_sample == BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE, "NONE");
  AppendField(&field, cie.bits_per_sample & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16, "16");
  AppendField(&field, cie.bits_per_sample & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24, "24");
  res << std::format("\tbits_depth: {} (0x{:x})\n", field,
                     static_cast<uint32_t>(cie.bits_per_sample));

  res << std::format("\tversion: 0x{:x} v4={} ll={}\n", cie.version, cie.hasFeatureLHDCV4,
                     cie.hasFeatureLL);
  return res.str();
}

const tA2DP_ENCODER_INTERFACE* A2DP_VendorGetEncoderInterfaceLhdcV3(const uint8_t* p_codec_info) {
  if (p_codec_info == nullptr || !A2DP_IsCodecValidLhdcV3(p_codec_info)) {
    return nullptr;
  }
  return &a2dp_encoder_interface_lhdcv3;
}

bool A2DP_VendorAdjustCodecLhdcV3(uint8_t* p_codec_info) {
  tA2DP_LHDCV3_CIE cfg_cie;
  if (p_codec_info == nullptr) {
    return false;
  }
  return A2DP_ParseInfoLhdcV3(&cfg_cie, p_codec_info, true) == A2DP_SUCCESS;
}

bool A2DP_VendorInitCodecConfigLhdcV3(AvdtpSepConfig* p_cfg) {
  if (p_cfg == nullptr) {
    return false;
  }
  if (A2DP_BuildInfoLhdcV3(AVDT_MEDIA_TYPE_AUDIO, &a2dp_lhdcv3_source_caps, p_cfg->codec_info) !=
      A2DP_SUCCESS) {
    return false;
  }
#if (BTA_AV_CO_CP_SCMS_T == TRUE)
  uint8_t* p = p_cfg->protect_info;
  *p++ = AVDT_CP_LOSC;
  UINT16_TO_STREAM(p, AVDT_CP_SCMS_T_ID);
  p_cfg->num_protect = 1;
#endif
  return true;
}

A2dpCodecConfigLhdcV3Source::A2dpCodecConfigLhdcV3Source(btav_a2dp_codec_priority_t codec_priority)
    : A2dpCodecConfigLhdcV3Base(BTAV_A2DP_CODEC_INDEX_SOURCE_LHDCV3,
                                A2DP_VendorCodecIndexStrLhdcV3(), codec_priority, true) {
  codec_local_capability_.sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_NONE;
  if (a2dp_lhdcv3_source_caps.sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_44100) {
    codec_local_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_44100;
  }
  if (a2dp_lhdcv3_source_caps.sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_48000) {
    codec_local_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
  }
  if (a2dp_lhdcv3_source_caps.sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_96000) {
    codec_local_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_96000;
  }
  codec_local_capability_.bits_per_sample = a2dp_lhdcv3_source_caps.bits_per_sample;
  codec_local_capability_.channel_mode = BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO;
}

A2dpCodecConfigLhdcV3Source::~A2dpCodecConfigLhdcV3Source() {}

bool A2dpCodecConfigLhdcV3Source::init() {
  if (!osi_property_get_bool("persist.bluetooth.a2dp.lhdc", false)) {
    log::info("LHDCv3 disabled by persist.bluetooth.a2dp.lhdc");
    return false;
  }
  if (!A2DP_VendorLoadEncoderLhdcV3()) {
    log::error("cannot load the LHDCv3 encoder");
    return false;
  }
  return true;
}

bool A2dpCodecConfigLhdcV3Source::useRtpHeaderMarkerBit() const { return false; }

static bool select_best_sample_rate(uint8_t sampleRate, tA2DP_LHDCV3_CIE* p_result,
                                    btav_a2dp_codec_config_t* p_codec_config) {
  if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_48000) {
    p_result->sampleRate = A2DP_LHDCV3_SAMPLING_FREQ_48000;
    p_codec_config->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
    return true;
  }
  if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_44100) {
    p_result->sampleRate = A2DP_LHDCV3_SAMPLING_FREQ_44100;
    p_codec_config->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_44100;
    return true;
  }
  if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_96000) {
    p_result->sampleRate = A2DP_LHDCV3_SAMPLING_FREQ_96000;
    p_codec_config->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_96000;
    return true;
  }
  return false;
}

static bool select_audio_sample_rate(const btav_a2dp_codec_config_t* p_audio_cfg,
                                     uint8_t sampleRate, tA2DP_LHDCV3_CIE* p_result,
                                     btav_a2dp_codec_config_t* p_codec_config) {
  switch (p_audio_cfg->sample_rate) {
    case BTAV_A2DP_CODEC_SAMPLE_RATE_48000:
      if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_48000) {
        p_result->sampleRate = A2DP_LHDCV3_SAMPLING_FREQ_48000;
        p_codec_config->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
        return true;
      }
      break;
    case BTAV_A2DP_CODEC_SAMPLE_RATE_44100:
      if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_44100) {
        p_result->sampleRate = A2DP_LHDCV3_SAMPLING_FREQ_44100;
        p_codec_config->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_44100;
        return true;
      }
      break;
    case BTAV_A2DP_CODEC_SAMPLE_RATE_96000:
      if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_96000) {
        p_result->sampleRate = A2DP_LHDCV3_SAMPLING_FREQ_96000;
        p_codec_config->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_96000;
        return true;
      }
      break;
    default:
      break;
  }
  return false;
}

static bool select_best_bits_per_sample(btav_a2dp_codec_bits_per_sample_t bps,
                                        tA2DP_LHDCV3_CIE* p_result,
                                        btav_a2dp_codec_config_t* p_codec_config) {
  if (bps & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24) {
    p_codec_config->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
    p_result->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
    return true;
  }
  if (bps & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16) {
    p_codec_config->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
    p_result->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
    return true;
  }
  return false;
}

static bool select_audio_bits_per_sample(const btav_a2dp_codec_config_t* p_audio_cfg,
                                         btav_a2dp_codec_bits_per_sample_t bps,
                                         tA2DP_LHDCV3_CIE* p_result,
                                         btav_a2dp_codec_config_t* p_codec_config) {
  switch (p_audio_cfg->bits_per_sample) {
    case BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24:
      if (bps & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24) {
        p_codec_config->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
        p_result->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
        return true;
      }
      break;
    case BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16:
      if (bps & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16) {
        p_codec_config->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
        p_result->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
        return true;
      }
      break;
    default:
      break;
  }
  return false;
}

tA2DP_STATUS A2dpCodecConfigLhdcV3Base::setCodecConfig(const uint8_t* p_peer_codec_info,
                                                       bool is_capability,
                                                       uint8_t* p_result_codec_config) {
  std::lock_guard<std::recursive_mutex> lock(codec_mutex_);
  tA2DP_LHDCV3_CIE sink_info_cie;
  tA2DP_LHDCV3_CIE result_config_cie;
  uint8_t sampleRate = 0;
  btav_a2dp_codec_bits_per_sample_t bitsPerSample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE;

  btav_a2dp_codec_config_t saved_codec_config = codec_config_;
  btav_a2dp_codec_config_t saved_codec_selectable_capability = codec_selectable_capability_;
  btav_a2dp_codec_config_t saved_codec_user_config = codec_user_config_;
  btav_a2dp_codec_config_t saved_codec_audio_config = codec_audio_config_;
  uint8_t saved_ota_codec_config[AVDT_CODEC_SIZE];
  uint8_t saved_ota_codec_peer_capability[AVDT_CODEC_SIZE];
  uint8_t saved_ota_codec_peer_config[AVDT_CODEC_SIZE];
  memcpy(saved_ota_codec_config, ota_codec_config_, sizeof(ota_codec_config_));
  memcpy(saved_ota_codec_peer_capability, ota_codec_peer_capability_,
         sizeof(ota_codec_peer_capability_));
  memcpy(saved_ota_codec_peer_config, ota_codec_peer_config_, sizeof(ota_codec_peer_config_));

  tA2DP_STATUS status = A2DP_ParseInfoLhdcV3(&sink_info_cie, p_peer_codec_info, is_capability);
  if (status != A2DP_SUCCESS) {
    goto fail;
  }

  // Our liblhdcBT_enc.so only encodes LHDC v3/v4 (LLAC is unsupported by prebuilt lib).
  if ((sink_info_cie.version & (A2DP_LHDCV3_VER_3 | A2DP_LHDCV3_VER_4)) == 0 &&
      sink_info_cie.hasFeatureLLAC) {
    status = AVDTP_UNSUPPORTED_CONFIGURATION;
    goto fail;
  }

  memset(&result_config_cie, 0, sizeof(result_config_cie));
  result_config_cie.vendorId = a2dp_lhdcv3_source_caps.vendorId;
  result_config_cie.codecId = a2dp_lhdcv3_source_caps.codecId;

  // Negotiate single version bit for OTA config
  if ((sink_info_cie.version & A2DP_LHDCV3_VER_4) || sink_info_cie.hasFeatureLHDCV4) {
    result_config_cie.version =
            (sink_info_cie.version & A2DP_LHDCV3_VER_4) ? A2DP_LHDCV3_VER_4 : A2DP_LHDCV3_VER_3;
    result_config_cie.hasFeatureLHDCV4 = sink_info_cie.hasFeatureLHDCV4;
  } else {
    uint8_t ver_intersect = sink_info_cie.version & a2dp_lhdcv3_source_caps.version;
    result_config_cie.version = (ver_intersect & A2DP_LHDCV3_VER_3) ? A2DP_LHDCV3_VER_3 : ver_intersect;
  }
  if (result_config_cie.version == A2DP_LHDCV3_VER_NS) {
    status = AVDTP_UNSUPPORTED_CONFIGURATION;
    goto fail;
  }

  sampleRate = a2dp_lhdcv3_source_caps.sampleRate & sink_info_cie.sampleRate;
  codec_config_.sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_NONE;
  switch (codec_user_config_.sample_rate) {
    case BTAV_A2DP_CODEC_SAMPLE_RATE_44100:
      if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_44100) {
        result_config_cie.sampleRate = A2DP_LHDCV3_SAMPLING_FREQ_44100;
        codec_config_.sample_rate = codec_user_config_.sample_rate;
      }
      break;
    case BTAV_A2DP_CODEC_SAMPLE_RATE_48000:
      if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_48000) {
        result_config_cie.sampleRate = A2DP_LHDCV3_SAMPLING_FREQ_48000;
        codec_config_.sample_rate = codec_user_config_.sample_rate;
      }
      break;
    case BTAV_A2DP_CODEC_SAMPLE_RATE_96000:
      if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_96000) {
        result_config_cie.sampleRate = A2DP_LHDCV3_SAMPLING_FREQ_96000;
        codec_config_.sample_rate = codec_user_config_.sample_rate;
      }
      break;
    default:
      break;
  }

  if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_44100) {
    codec_selectable_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_44100;
  }
  if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_48000) {
    codec_selectable_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
  }
  if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_96000) {
    codec_selectable_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_96000;
  }

  if (codec_config_.sample_rate == BTAV_A2DP_CODEC_SAMPLE_RATE_NONE &&
      !select_audio_sample_rate(&codec_audio_config_, sampleRate, &result_config_cie,
                                &codec_config_) &&
      !select_best_sample_rate(
              a2dp_lhdcv3_source_default_caps.sampleRate & sink_info_cie.sampleRate,
              &result_config_cie, &codec_config_) &&
      !select_best_sample_rate(sampleRate, &result_config_cie, &codec_config_)) {
    status = A2DP_NOT_SUPPORTED_SAMPLING_FREQUENCY;
    goto fail;
  }
  codec_user_config_.sample_rate = codec_config_.sample_rate;

  bitsPerSample = a2dp_lhdcv3_source_caps.bits_per_sample & sink_info_cie.bits_per_sample;
  codec_selectable_capability_.bits_per_sample |= bitsPerSample;
  codec_config_.bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE;
  switch (codec_user_config_.bits_per_sample) {
    case BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16:
      if (bitsPerSample & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16) {
        result_config_cie.bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
        codec_config_.bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
      }
      break;
    case BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24:
      if (bitsPerSample & BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24) {
        result_config_cie.bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
        codec_config_.bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
      }
      break;
    default:
      break;
  }

  if (codec_config_.bits_per_sample == BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE &&
      !select_audio_bits_per_sample(&codec_audio_config_, bitsPerSample, &result_config_cie,
                                     &codec_config_) &&
      !select_best_bits_per_sample(
              a2dp_lhdcv3_source_default_caps.bits_per_sample & sink_info_cie.bits_per_sample,
              &result_config_cie, &codec_config_) &&
      !select_best_bits_per_sample(bitsPerSample, &result_config_cie, &codec_config_)) {
    status = A2DP_NOT_SUPPORTED_BIT_RATE;
    goto fail;
  }
  codec_user_config_.bits_per_sample = codec_config_.bits_per_sample;

  codec_user_config_.channel_mode = BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO;
  codec_selectable_capability_.channel_mode = BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO;
  codec_config_.channel_mode = BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO;

  result_config_cie.chSplitMode =
          (sink_info_cie.chSplitMode & A2DP_LHDCV3_CH_SPLIT_TWS)
                  ? A2DP_LHDCV3_CH_SPLIT_TWS
                  : A2DP_LHDCV3_CH_SPLIT_NONE;
  result_config_cie.maxTargetBitrate = sink_info_cie.maxTargetBitrate;
  result_config_cie.hasFeatureLL = a2dp_lhdcv3_source_caps.hasFeatureLL && sink_info_cie.hasFeatureLL;
  result_config_cie.hasFeatureMinBitrate = sink_info_cie.hasFeatureMinBitrate;
  result_config_cie.hasFeatureMETA = false;
  result_config_cie.hasFeatureAR = false;
  result_config_cie.hasFeatureJAS = false;
  result_config_cie.hasFeatureLARC = false;
  result_config_cie.hasFeatureLLAC = false;

  if ((codec_user_config_.codec_specific_1 & A2DP_LHDC_VENDOR_CMD_MASK) !=
      A2DP_LHDC_QUALITY_MAGIC_NUM) {
    codec_user_config_.codec_specific_1 &= ~(A2DP_LHDC_VENDOR_CMD_MASK | A2DP_LHDC_QUALITY_MASK);
    codec_user_config_.codec_specific_1 |= (A2DP_LHDC_QUALITY_MAGIC_NUM | A2DP_LHDC_QUALITY_ABR);
  } else {
    uint8_t qmode = codec_user_config_.codec_specific_1 & A2DP_LHDC_QUALITY_MASK;
    if (qmode == A2DP_LHDC_QUALITY_HIGH1) {
      qmode = A2DP_LHDC_QUALITY_HIGH;
    }
    uint8_t max_q = A2DP_LHDC_QUALITY_HIGH;
    if (result_config_cie.maxTargetBitrate == A2DP_LHDCV3_MAX_BIT_RATE_500K) {
      max_q = A2DP_LHDC_QUALITY_MID;
    } else if (result_config_cie.maxTargetBitrate == A2DP_LHDCV3_MAX_BIT_RATE_400K) {
      max_q = A2DP_LHDC_QUALITY_LOW;
    }
    if (qmode != A2DP_LHDC_QUALITY_ABR && qmode > max_q) {
      qmode = max_q;
    }
    codec_user_config_.codec_specific_1 &= ~A2DP_LHDC_QUALITY_MASK;
    codec_user_config_.codec_specific_1 |= qmode;
  }

  if (A2DP_BuildInfoLhdcV3(AVDT_MEDIA_TYPE_AUDIO, &result_config_cie, p_result_codec_config) !=
      A2DP_SUCCESS) {
    status = AVDTP_UNSUPPORTED_CONFIGURATION;
    goto fail;
  }

  if (codec_user_config_.codec_specific_1 != 0) {
    codec_config_.codec_specific_1 = codec_user_config_.codec_specific_1;
  }

  status = A2DP_BuildInfoLhdcV3(AVDT_MEDIA_TYPE_AUDIO, &sink_info_cie,
                                is_capability ? ota_codec_peer_capability_ : ota_codec_peer_config_);
  log::assert_that(status == A2DP_SUCCESS, "assert failed: status == A2DP_SUCCESS");

  status = A2DP_BuildInfoLhdcV3(AVDT_MEDIA_TYPE_AUDIO, &result_config_cie, ota_codec_config_);
  log::assert_that(status == A2DP_SUCCESS, "assert failed: status == A2DP_SUCCESS");
  return A2DP_SUCCESS;

fail:
  codec_config_ = saved_codec_config;
  codec_selectable_capability_ = saved_codec_selectable_capability;
  codec_user_config_ = saved_codec_user_config;
  codec_audio_config_ = saved_codec_audio_config;
  memcpy(ota_codec_config_, saved_ota_codec_config, sizeof(ota_codec_config_));
  memcpy(ota_codec_peer_capability_, saved_ota_codec_peer_capability,
         sizeof(ota_codec_peer_capability_));
  memcpy(ota_codec_peer_config_, saved_ota_codec_peer_config, sizeof(ota_codec_peer_config_));
  return status;
}

bool A2dpCodecConfigLhdcV3Base::setPeerCodecCapabilities(const uint8_t* p_peer_codec_capabilities) {
  std::lock_guard<std::recursive_mutex> lock(codec_mutex_);
  tA2DP_LHDCV3_CIE peer_info_cie;
  btav_a2dp_codec_config_t saved_codec_selectable_capability = codec_selectable_capability_;
  uint8_t saved_ota_codec_peer_capability[AVDT_CODEC_SIZE];
  memcpy(saved_ota_codec_peer_capability, ota_codec_peer_capability_,
         sizeof(ota_codec_peer_capability_));

  if (p_peer_codec_capabilities == nullptr ||
      A2DP_ParseInfoLhdcV3(&peer_info_cie, p_peer_codec_capabilities, true) != A2DP_SUCCESS) {
    goto fail;
  }

  {
    uint8_t sampleRate = a2dp_lhdcv3_source_caps.sampleRate & peer_info_cie.sampleRate;
    if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_44100) {
      codec_selectable_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_44100;
    }
    if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_48000) {
      codec_selectable_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
    }
    if (sampleRate & A2DP_LHDCV3_SAMPLING_FREQ_96000) {
      codec_selectable_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_96000;
    }
  }

  codec_selectable_capability_.bits_per_sample |=
          (a2dp_lhdcv3_source_caps.bits_per_sample & peer_info_cie.bits_per_sample);
  codec_selectable_capability_.channel_mode = BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO;

  log::assert_that(
          A2DP_BuildInfoLhdcV3(AVDT_MEDIA_TYPE_AUDIO, &peer_info_cie, ota_codec_peer_capability_) ==
                  A2DP_SUCCESS,
          "assert failed: A2DP_BuildInfoLhdcV3");
  return true;

fail:
  codec_selectable_capability_ = saved_codec_selectable_capability;
  memcpy(ota_codec_peer_capability_, saved_ota_codec_peer_capability,
         sizeof(ota_codec_peer_capability_));
  return false;
}

bool A2DP_VendorGetMaxBitRateLhdcV3(uint32_t* retval, const uint8_t* p_codec_info) {
  tA2DP_LHDCV3_CIE cie;
  if (p_codec_info == nullptr || retval == nullptr ||
      A2DP_ParseInfoLhdcV3(&cie, p_codec_info, true) != A2DP_SUCCESS) {
    return false;
  }
  switch (cie.maxTargetBitrate) {
    case A2DP_LHDCV3_MAX_BIT_RATE_900K:
      *retval = A2DP_LHDC_QUALITY_HIGH;
      return true;
    case A2DP_LHDCV3_MAX_BIT_RATE_500K:
      *retval = A2DP_LHDC_QUALITY_MID;
      return true;
    case A2DP_LHDCV3_MAX_BIT_RATE_400K:
      *retval = A2DP_LHDC_QUALITY_LOW;
      return true;
    default:
      return false;
  }
}

bool A2DP_VendorIsV4LhdcV3(const uint8_t* p_codec_info) {
  tA2DP_LHDCV3_CIE cie;
  if (p_codec_info == nullptr ||
      A2DP_ParseInfoLhdcV3(&cie, p_codec_info, false) != A2DP_SUCCESS) {
    return false;
  }
  return cie.hasFeatureLHDCV4 || (cie.version == A2DP_LHDCV3_VER_4);
}

bool A2DP_VendorHasLLFlagLhdcV3(uint8_t* retval, const uint8_t* p_codec_info) {
  tA2DP_LHDCV3_CIE cie;
  if (p_codec_info == nullptr || retval == nullptr ||
      A2DP_ParseInfoLhdcV3(&cie, p_codec_info, false) != A2DP_SUCCESS) {
    return false;
  }
  *retval = cie.hasFeatureLL ? 1 : 0;
  return true;
}

bool A2DP_VendorHasMinBitrateLimitLhdcV3(uint8_t* retval, const uint8_t* p_codec_info) {
  tA2DP_LHDCV3_CIE cie;
  if (p_codec_info == nullptr || retval == nullptr ||
      A2DP_ParseInfoLhdcV3(&cie, p_codec_info, false) != A2DP_SUCCESS) {
    return false;
  }
  *retval = cie.hasFeatureMinBitrate ? 1 : 0;
  return true;
}
