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

/******************************************************************************
 *
 *  Utility functions to help build and parse the LHDCV5 Codec Information
 *  Element and Media Payload.
 *
 ******************************************************************************/

#define LOG_TAG "bluetooth-a2dp"

#include "a2dp_vendor_lhdcv5.h"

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
#include "a2dp_vendor_lhdcv5_constants.h"
#include "a2dp_vendor_lhdcv5_encoder.h"
#include "avdt_api.h"
#include "internal_include/bt_trace.h"
#include "osi/include/osi.h"
#include "osi/include/properties.h"
#include "stack/include/bt_hdr.h"

using namespace bluetooth;

// data type for the LHDC Codec Information Element
typedef struct {
  uint32_t vendorId;         /* Vendor ID */
  uint16_t codecId;          /* Codec ID */
  uint8_t sampleRate;        /* Sampling Frequency Type */
  uint8_t bitsPerSample;     /* Bits Per Sample Type */
  uint8_t channelMode;       /* Channel Mode */
  uint8_t version;           /* Codec SubVersion Number */
  uint8_t frameLenType;      /* Frame Length Type */
  uint8_t maxTargetBitrate;  /* Max Target Bit Rate Type */
  uint8_t minTargetBitrate;  /* Min Target Bit Rate Type */
  bool hasFeatureAR;         /* FeatureSupported: AR */
  bool hasFeatureJAS;        /* FeatureSupported: JAS */
  bool hasFeatureMETA;       /* FeatureSupported: META */
  bool hasFeatureLL;         /* FeatureSupported: Low Latency */
  bool hasFeatureLLESS48K;   /* FeatureSupported: Lossless enable/disable (standard 48 KHz) */
  bool hasFeatureLLESS24Bit; /* Lossless extended configurable: 24 bit-per-sample */
  bool hasFeatureLLESS96K;   /* Lossless extended configurable: 96 KHz */
} tA2DP_LHDCV5_CIE;

// source capabilities
static const tA2DP_LHDCV5_CIE a2dp_lhdcv5_source_caps = {
        .vendorId = A2DP_LHDC_VENDOR_ID,
        .codecId = A2DP_LHDCV5_CODEC_ID,
        .sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_44100 | A2DP_LHDCV5_SAMPLING_FREQ_48000 |
                      A2DP_LHDCV5_SAMPLING_FREQ_96000 | A2DP_LHDCV5_SAMPLING_FREQ_192000,
        .bitsPerSample = A2DP_LHDCV5_BIT_FMT_16 | A2DP_LHDCV5_BIT_FMT_24,
        .channelMode = A2DP_LHDCV5_CHANNEL_MODE_STEREO,
        .version = A2DP_LHDCV5_VER_1,
        .frameLenType = A2DP_LHDCV5_FRAME_LEN_5MS,
        .maxTargetBitrate = A2DP_LHDCV5_MAX_BIT_RATE_1000K,
        .minTargetBitrate = A2DP_LHDCV5_MIN_BIT_RATE_64K,
        .hasFeatureAR = false,
        .hasFeatureJAS = false,
        .hasFeatureMETA = false,
        .hasFeatureLL = true,
        .hasFeatureLLESS48K = false,
        .hasFeatureLLESS24Bit = false,
        .hasFeatureLLESS96K = false,
};

// default source capabilities for best select
static const tA2DP_LHDCV5_CIE a2dp_lhdcv5_source_default_caps = {
        .vendorId = A2DP_LHDC_VENDOR_ID,
        .codecId = A2DP_LHDCV5_CODEC_ID,
        .sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_48000,
        .bitsPerSample = A2DP_LHDCV5_BIT_FMT_24,
        .channelMode = A2DP_LHDCV5_CHANNEL_MODE_STEREO,
        .version = A2DP_LHDCV5_VER_1,
        .frameLenType = A2DP_LHDCV5_FRAME_LEN_5MS,
        .maxTargetBitrate = A2DP_LHDCV5_MAX_BIT_RATE_1000K,
        .minTargetBitrate = A2DP_LHDCV5_MIN_BIT_RATE_64K,
        .hasFeatureAR = false,
        .hasFeatureJAS = false,
        .hasFeatureMETA = false,
        .hasFeatureLL = true,
        .hasFeatureLLESS48K = false,
        .hasFeatureLLESS24Bit = false,
        .hasFeatureLLESS96K = false,
};

// sink capabilities
static const tA2DP_LHDCV5_CIE a2dp_lhdcv5_sink_caps = {
        .vendorId = A2DP_LHDC_VENDOR_ID,
        .codecId = A2DP_LHDCV5_CODEC_ID,
        .sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_44100 | A2DP_LHDCV5_SAMPLING_FREQ_48000 |
                      A2DP_LHDCV5_SAMPLING_FREQ_96000 | A2DP_LHDCV5_SAMPLING_FREQ_192000,
        .bitsPerSample = A2DP_LHDCV5_BIT_FMT_16 | A2DP_LHDCV5_BIT_FMT_24 | A2DP_LHDCV5_BIT_FMT_32,
        .channelMode = A2DP_LHDCV5_CHANNEL_MODE_STEREO,
        .version = A2DP_LHDCV5_VER_1,
        .frameLenType = A2DP_LHDCV5_FRAME_LEN_5MS,
        .maxTargetBitrate = A2DP_LHDCV5_MAX_BIT_RATE_1000K,
        .minTargetBitrate = A2DP_LHDCV5_MIN_BIT_RATE_64K,
        .hasFeatureAR = false,
        .hasFeatureJAS = false,
        .hasFeatureMETA = false,
        .hasFeatureLL = true,
        .hasFeatureLLESS48K = false,
        .hasFeatureLLESS24Bit = false,
        .hasFeatureLLESS96K = false,
};

typedef struct {
  btav_a2dp_codec_config_t* _codec_config_;
  btav_a2dp_codec_config_t* _codec_local_capability_;
  btav_a2dp_codec_config_t* _codec_selectable_capability_;
  btav_a2dp_codec_config_t* _codec_user_config_;
  btav_a2dp_codec_config_t* _codec_audio_config_;
} tA2DP_CODEC_CONFIGS_PACK;

typedef struct {
  uint8_t featureCode;
  uint8_t inSpecBank;
  uint8_t bitPos;
  int64_t value;
} tA2DP_LHDC_FEATURE_POS;

static const tA2DP_LHDC_FEATURE_POS a2dp_lhdcv5_source_spec_LL = {
        LHDCV5_FEATURE_CODE_LL,
        LHDCV5_FEATURE_ON_A2DP_SPECIFIC_2,
        LHDCV5_FEATURE_LL_SPEC_BIT_POS,
        0x1ULL << LHDCV5_FEATURE_LL_SPEC_BIT_POS,
};

static bool A2DP_IsFeatureInUserConfigLhdcV5(tA2DP_CODEC_CONFIGS_PACK* cfgsPtr,
                                             uint8_t featureCode) {
  if (cfgsPtr == nullptr) {
    log::error("invalid cfgsPtr parameter");
    return false;
  }

  switch (featureCode) {
    case LHDCV5_FEATURE_CODE_LL:
      return LHDCV5_CHECK_IN_A2DP_SPEC(cfgsPtr->_codec_user_config_,
                                       a2dp_lhdcv5_source_spec_LL.inSpecBank,
                                       a2dp_lhdcv5_source_spec_LL.value);
    default:
      break;
  }
  return false;
}

static bool A2DP_IsFeatureInCodecConfigLhdcV5(tA2DP_CODEC_CONFIGS_PACK* cfgsPtr,
                                              uint8_t featureCode) {
  if (cfgsPtr == nullptr) {
    log::error("invalid cfgsPtr parameter");
    return false;
  }

  switch (featureCode) {
    case LHDCV5_FEATURE_CODE_LL:
      return LHDCV5_CHECK_IN_A2DP_SPEC(cfgsPtr->_codec_config_,
                                       a2dp_lhdcv5_source_spec_LL.inSpecBank,
                                       a2dp_lhdcv5_source_spec_LL.value);
    default:
      break;
  }
  return false;
}

static void A2DP_UpdateFeatureToSpecLhdcV5(tA2DP_CODEC_CONFIGS_PACK* cfgsPtr, uint16_t toCodecCfg,
                                           bool hasFeature, uint8_t toSpec, int64_t value) {
  if (cfgsPtr == nullptr) {
    log::error("invalid cfgsPtr parameter");
    return;
  }

  if (toCodecCfg & A2DP_LHDC_TO_A2DP_CODEC_CONFIG_) {
    LHDC_SETUP_A2DP_SPEC(cfgsPtr->_codec_config_, toSpec, hasFeature, value);
  }
  if (toCodecCfg & A2DP_LHDC_TO_A2DP_CODEC_LOCAL_CAP_) {
    LHDC_SETUP_A2DP_SPEC(cfgsPtr->_codec_local_capability_, toSpec, hasFeature, value);
  }
  if (toCodecCfg & A2DP_LHDC_TO_A2DP_CODEC_SELECT_CAP_) {
    LHDC_SETUP_A2DP_SPEC(cfgsPtr->_codec_selectable_capability_, toSpec, hasFeature, value);
  }
  if (toCodecCfg & A2DP_LHDC_TO_A2DP_CODEC_USER_) {
    LHDC_SETUP_A2DP_SPEC(cfgsPtr->_codec_user_config_, toSpec, hasFeature, value);
  }
  if (toCodecCfg & A2DP_LHDC_TO_A2DP_CODEC_AUDIO_) {
    LHDC_SETUP_A2DP_SPEC(cfgsPtr->_codec_audio_config_, toSpec, hasFeature, value);
  }
}

static void A2DP_UpdateFeatureToA2dpConfigLhdcV5(tA2DP_CODEC_CONFIGS_PACK* cfgsPtr,
                                                 uint8_t featureCode, uint16_t toCodecCfg,
                                                 bool hasFeature) {
  if (cfgsPtr == nullptr) {
    log::error("invalid cfgsPtr parameter");
    return;
  }

  switch (featureCode) {
    case LHDCV5_FEATURE_CODE_LL:
      A2DP_UpdateFeatureToSpecLhdcV5(cfgsPtr, toCodecCfg, hasFeature,
                                     a2dp_lhdcv5_source_spec_LL.inSpecBank,
                                     a2dp_lhdcv5_source_spec_LL.value);
      break;
    default:
      break;
  }
}

static const tA2DP_ENCODER_INTERFACE a2dp_encoder_interface_lhdcv5 = {
        a2dp_vendor_lhdcv5_encoder_init,
        a2dp_vendor_lhdcv5_encoder_cleanup,
        a2dp_vendor_lhdcv5_feeding_reset,
        a2dp_vendor_lhdcv5_feeding_flush,
        a2dp_vendor_lhdcv5_get_encoder_interval_ms,
        a2dp_vendor_lhdcv5_get_effective_frame_size,
        a2dp_vendor_lhdcv5_send_frames,
        a2dp_vendor_lhdcv5_set_transmit_queue_length,
        a2dp_vendor_lhdcv5_encoder_select_slot,
};

UNUSED_ATTR static tA2DP_STATUS A2DP_CodecInfoMatchesCapabilityLhdcV5(const tA2DP_LHDCV5_CIE* p_cap,
                                                                      const uint8_t* p_codec_info,
                                                                      bool is_capability);

static bool is_codec_version_supported(uint8_t version, bool is_source) {
  const tA2DP_LHDCV5_CIE* p_a2dp_lhdcv5_caps =
          (is_source) ? &a2dp_lhdcv5_source_caps : &a2dp_lhdcv5_sink_caps;

  if ((version & p_a2dp_lhdcv5_caps->version) != A2DP_LHDCV5_VER_NS) {
    return true;
  }

  log::debug("unsupported version! peer:{} local:{}", version, p_a2dp_lhdcv5_caps->version);
  return false;
}

static tA2DP_STATUS A2DP_BuildInfoLhdcV5(uint8_t media_type, const tA2DP_LHDCV5_CIE* p_ie,
                                         uint8_t* p_result) {
  const uint8_t* tmpInfo = p_result;
  uint8_t para = 0;

  if (p_ie == nullptr || p_result == nullptr) {
    log::error("nullptr input");
    return A2DP_INVALID_CODEC_PARAMETER;
  }

  *p_result++ = A2DP_LHDCV5_CODEC_LEN;   // H0
  *p_result++ = (media_type << 4);       // H1
  *p_result++ = A2DP_MEDIA_CT_NON_A2DP;  // H2

  // Vendor ID(P0-P3) and Codec ID(P4-P5)
  *p_result++ = (uint8_t)(p_ie->vendorId & 0x000000FF);
  *p_result++ = (uint8_t)((p_ie->vendorId & 0x0000FF00) >> 8);
  *p_result++ = (uint8_t)((p_ie->vendorId & 0x00FF0000) >> 16);
  *p_result++ = (uint8_t)((p_ie->vendorId & 0xFF000000) >> 24);
  *p_result++ = (uint8_t)(p_ie->codecId & 0x00FF);
  *p_result++ = (uint8_t)((p_ie->codecId & 0xFF00) >> 8);

  para = 0;
  // P6[5:0] Sampling Frequency
  if ((p_ie->sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_MASK) != A2DP_LHDCV5_SAMPLING_FREQ_NS) {
    para |= (p_ie->sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_MASK);
  } else {
    log::error("invalid sample rate (0x{:02X})", p_ie->sampleRate);
    return A2DP_INVALID_CODEC_PARAMETER;
  }
  *p_result++ = para;
  para = 0;

  // P7[2:0] Bit Depth
  if ((p_ie->bitsPerSample & A2DP_LHDCV5_BIT_FMT_MASK) != A2DP_LHDCV5_BIT_FMT_NS) {
    para |= (p_ie->bitsPerSample & A2DP_LHDCV5_BIT_FMT_MASK);
  } else {
    log::error("invalid bits per sample (0x{:02X})", p_ie->bitsPerSample);
    return A2DP_INVALID_CODEC_PARAMETER;
  }
  // P7[5:4] Max Target Bit Rate, P7[7:6] Min Target Bit Rate
  para |= (p_ie->maxTargetBitrate & A2DP_LHDCV5_MAX_BIT_RATE_MASK);
  para |= (p_ie->minTargetBitrate & A2DP_LHDCV5_MIN_BIT_RATE_MASK);
  *p_result++ = para;
  para = 0;

  // P8[3:0] Codec SubVersion
  if ((p_ie->version & A2DP_LHDCV5_VERSION_MASK) != A2DP_LHDCV5_VER_NS) {
    para |= (p_ie->version & A2DP_LHDCV5_VERSION_MASK);
  } else {
    log::error("invalid codec subversion (0x{:02X})", p_ie->version);
    return A2DP_INVALID_CODEC_PARAMETER;
  }
  // P8[5:4] Frame Length Type
  if ((p_ie->frameLenType & A2DP_LHDCV5_FRAME_LEN_MASK) != A2DP_LHDCV5_FRAME_LEN_NS) {
    para |= (p_ie->frameLenType & A2DP_LHDCV5_FRAME_LEN_MASK);
  } else {
    log::error("invalid frame length type (0x{:02X})", p_ie->frameLenType);
    return A2DP_INVALID_CODEC_PARAMETER;
  }
  *p_result++ = para;
  para = 0;

  // P9[6] HasLL
  if (p_ie->hasFeatureLL) {
    para |= A2DP_LHDCV5_FEATURE_LL;
  }
  *p_result++ = para;
  para = 0;

  // P10
  *p_result++ = para;

  (void)tmpInfo;
  return A2DP_SUCCESS;
}

static tA2DP_STATUS A2DP_ParseInfoLhdcV5(tA2DP_LHDCV5_CIE* p_ie, const uint8_t* p_codec_info,
                                         bool is_capability) {
  uint8_t losc;
  uint8_t media_type;
  tA2DP_CODEC_TYPE codec_type;

  if (p_ie == nullptr || p_codec_info == nullptr) {
    log::error("nullptr input");
    return A2DP_INVALID_CODEC_PARAMETER;
  }

  losc = *p_codec_info++;
  if (losc != A2DP_LHDCV5_CODEC_LEN) {
    log::error("wrong length {}", losc);
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }

  media_type = (*p_codec_info++) >> 4;
  codec_type = static_cast<tA2DP_CODEC_TYPE>(*p_codec_info++);

  if (media_type != AVDT_MEDIA_TYPE_AUDIO || codec_type != A2DP_MEDIA_CT_NON_A2DP) {
    log::error("invalid media type 0x{:X} codec_type 0x{:X}", media_type, codec_type);
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }

  p_ie->vendorId = (*p_codec_info & 0x000000FF) | (*(p_codec_info + 1) << 8 & 0x0000FF00) |
                   (*(p_codec_info + 2) << 16 & 0x00FF0000) |
                   (*(p_codec_info + 3) << 24 & 0xFF000000);
  p_codec_info += 4;
  p_ie->codecId = (*p_codec_info & 0x00FF) | (*(p_codec_info + 1) << 8 & 0xFF00);
  p_codec_info += 2;
  if (p_ie->vendorId != A2DP_LHDC_VENDOR_ID || p_ie->codecId != A2DP_LHDCV5_CODEC_ID) {
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }

  p_ie->sampleRate = (*p_codec_info & A2DP_LHDCV5_SAMPLING_FREQ_MASK);
  if (p_ie->sampleRate == A2DP_LHDCV5_SAMPLING_FREQ_NS) {
    log::error("invalid sample rate 0x{:X}", p_ie->sampleRate);
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }
  p_codec_info += 1;

  p_ie->bitsPerSample = (*p_codec_info & A2DP_LHDCV5_BIT_FMT_MASK);
  if (p_ie->bitsPerSample == A2DP_LHDCV5_BIT_FMT_NS) {
    log::error("invalid bit per sample 0x{:X}", p_ie->bitsPerSample);
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }
  p_ie->maxTargetBitrate = (*p_codec_info & A2DP_LHDCV5_MAX_BIT_RATE_MASK);
  p_ie->minTargetBitrate = (*p_codec_info & A2DP_LHDCV5_MIN_BIT_RATE_MASK);
  p_codec_info += 1;

  p_ie->channelMode = A2DP_LHDCV5_CHANNEL_MODE_STEREO;

  p_ie->version = (*p_codec_info & A2DP_LHDCV5_VERSION_MASK);
  if (p_ie->version == A2DP_LHDCV5_VER_NS) {
    log::error("invalid version 0x{:X}", p_ie->version);
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }
  p_ie->frameLenType = (*p_codec_info & A2DP_LHDCV5_FRAME_LEN_MASK);
  if (p_ie->frameLenType == A2DP_LHDCV5_FRAME_LEN_NS) {
    log::error("invalid frame length mode 0x{:X}", p_ie->frameLenType);
    return AVDTP_UNSUPPORTED_CONFIGURATION;
  }
  p_codec_info += 1;

  p_ie->hasFeatureLL = ((*p_codec_info & A2DP_LHDCV5_FEATURE_LL) != 0);
  p_ie->hasFeatureAR = false;
  p_ie->hasFeatureJAS = false;
  p_ie->hasFeatureMETA = false;
  p_ie->hasFeatureLLESS48K = false;
  p_ie->hasFeatureLLESS24Bit = false;
  p_ie->hasFeatureLLESS96K = false;
  (void)is_capability;

  return A2DP_SUCCESS;
}

bool A2DP_IsCodecValidLhdcV5(const uint8_t* p_codec_info) {
  tA2DP_LHDCV5_CIE cfg_cie;
  return (A2DP_ParseInfoLhdcV5(&cfg_cie, p_codec_info, false) == A2DP_SUCCESS) ||
         (A2DP_ParseInfoLhdcV5(&cfg_cie, p_codec_info, true) == A2DP_SUCCESS);
}

bool A2DP_IsVendorSinkCodecSupportedLhdcV5(const uint8_t* p_codec_info) {
  tA2DP_LHDCV5_CIE cfg_cie;
  tA2DP_STATUS status = A2DP_ParseInfoLhdcV5(&cfg_cie, p_codec_info, false);
  if (status != A2DP_SUCCESS) {
    return false;
  }
  if (!is_codec_version_supported(cfg_cie.version, /*is_source*/ false)) {
    return false;
  }
  return A2DP_CodecInfoMatchesCapabilityLhdcV5(&a2dp_lhdcv5_sink_caps, p_codec_info, false) ==
         A2DP_SUCCESS;
}

static tA2DP_STATUS A2DP_CodecInfoMatchesCapabilityLhdcV5(const tA2DP_LHDCV5_CIE* p_cap,
                                                          const uint8_t* p_codec_info,
                                                          bool is_capability) {
  tA2DP_STATUS status;
  tA2DP_LHDCV5_CIE cfg_cie;

  if (p_cap == nullptr || p_codec_info == nullptr) {
    log::error("nullptr input");
    return A2DP_INVALID_CODEC_PARAMETER;
  }

  status = A2DP_ParseInfoLhdcV5(&cfg_cie, p_codec_info, is_capability);
  if (status != A2DP_SUCCESS) {
    return status;
  }

  if ((cfg_cie.sampleRate & p_cap->sampleRate) == 0) {
    return A2DP_NOT_SUPPORTED_SAMPLING_FREQUENCY;
  }

  if ((cfg_cie.bitsPerSample & p_cap->bitsPerSample) == 0) {
    return A2DP_NOT_SUPPORTED_BIT_RATE;
  }

  return A2DP_SUCCESS;
}

bool A2DP_VendorUsesRtpHeaderLhdcV5(UNUSED_ATTR bool content_protection_enabled,
                                    UNUSED_ATTR const uint8_t* p_codec_info) {
  return true;
}

const char* A2DP_VendorCodecNameLhdcV5(UNUSED_ATTR const uint8_t* p_codec_info) {
  return "LHDC V5";
}

bool A2DP_VendorCodecTypeEqualsLhdcV5(const uint8_t* p_codec_info_a,
                                      const uint8_t* p_codec_info_b) {
  tA2DP_LHDCV5_CIE lhdc_cie_a;
  tA2DP_LHDCV5_CIE lhdc_cie_b;

  if (p_codec_info_a == nullptr || p_codec_info_b == nullptr) {
    return false;
  }

  if (A2DP_ParseInfoLhdcV5(&lhdc_cie_a, p_codec_info_a, true) != A2DP_SUCCESS) {
    return false;
  }
  if (A2DP_ParseInfoLhdcV5(&lhdc_cie_b, p_codec_info_b, true) != A2DP_SUCCESS) {
    return false;
  }

  return true;
}

bool A2DP_VendorCodecEqualsLhdcV5(const uint8_t* p_codec_info_a, const uint8_t* p_codec_info_b) {
  tA2DP_LHDCV5_CIE lhdc_cie_a;
  tA2DP_LHDCV5_CIE lhdc_cie_b;

  if (p_codec_info_a == nullptr || p_codec_info_b == nullptr) {
    return false;
  }

  if (A2DP_ParseInfoLhdcV5(&lhdc_cie_a, p_codec_info_a, true) != A2DP_SUCCESS) {
    return false;
  }
  if (A2DP_ParseInfoLhdcV5(&lhdc_cie_b, p_codec_info_b, true) != A2DP_SUCCESS) {
    return false;
  }

  return (lhdc_cie_a.sampleRate == lhdc_cie_b.sampleRate) &&
         (lhdc_cie_a.bitsPerSample == lhdc_cie_b.bitsPerSample) &&
         (lhdc_cie_a.channelMode == lhdc_cie_b.channelMode) &&
         (lhdc_cie_a.frameLenType == lhdc_cie_b.frameLenType) &&
         (lhdc_cie_a.hasFeatureLL == lhdc_cie_b.hasFeatureLL) &&
         (lhdc_cie_a.hasFeatureLLESS48K == lhdc_cie_b.hasFeatureLLESS48K);
}

int A2DP_VendorGetBitRateLhdcV5(const uint8_t* p_codec_info) {
  tA2DP_LHDCV5_CIE lhdc_cie;

  if (p_codec_info == nullptr) {
    return -1;
  }
  if (A2DP_ParseInfoLhdcV5(&lhdc_cie, p_codec_info, false) != A2DP_SUCCESS) {
    return -1;
  }

  switch (lhdc_cie.maxTargetBitrate) {
    case A2DP_LHDCV5_MAX_BIT_RATE_1000K:
      return 1000000;
    case A2DP_LHDCV5_MAX_BIT_RATE_900K:
      return 900000;
    case A2DP_LHDCV5_MAX_BIT_RATE_500K:
      return 500000;
    case A2DP_LHDCV5_MAX_BIT_RATE_400K:
      return 400000;
    default:
      return 400000;
  }
}

int A2DP_VendorGetTrackSampleRateLhdcV5(const uint8_t* p_codec_info) {
  tA2DP_LHDCV5_CIE lhdc_cie;

  if (p_codec_info == nullptr ||
      A2DP_ParseInfoLhdcV5(&lhdc_cie, p_codec_info, false) != A2DP_SUCCESS) {
    return -1;
  }

  switch (lhdc_cie.sampleRate) {
    case A2DP_LHDCV5_SAMPLING_FREQ_44100:
      return 44100;
    case A2DP_LHDCV5_SAMPLING_FREQ_48000:
      return 48000;
    case A2DP_LHDCV5_SAMPLING_FREQ_96000:
      return 96000;
    case A2DP_LHDCV5_SAMPLING_FREQ_192000:
      return 192000;
  }

  return -1;
}

int A2DP_VendorGetTrackBitsPerSampleLhdcV5(const uint8_t* p_codec_info) {
  tA2DP_LHDCV5_CIE lhdc_cie;

  if (p_codec_info == nullptr ||
      A2DP_ParseInfoLhdcV5(&lhdc_cie, p_codec_info, false) != A2DP_SUCCESS) {
    return -1;
  }

  switch (lhdc_cie.bitsPerSample) {
    case A2DP_LHDCV5_BIT_FMT_16:
      return 16;
    case A2DP_LHDCV5_BIT_FMT_24:
      return 24;
    case A2DP_LHDCV5_BIT_FMT_32:
      return 32;
  }

  return -1;
}

int A2DP_VendorGetTrackChannelCountLhdcV5(const uint8_t* p_codec_info) {
  tA2DP_LHDCV5_CIE lhdc_cie;

  if (p_codec_info == nullptr ||
      A2DP_ParseInfoLhdcV5(&lhdc_cie, p_codec_info, false) != A2DP_SUCCESS) {
    return -1;
  }

  switch (lhdc_cie.channelMode) {
    case A2DP_LHDCV5_CHANNEL_MODE_MONO:
      return 1;
    case A2DP_LHDCV5_CHANNEL_MODE_DUAL:
    case A2DP_LHDCV5_CHANNEL_MODE_STEREO:
      return 2;
  }

  return -1;
}

int A2DP_VendorGetChannelModeCodeLhdcV5(const uint8_t* p_codec_info) {
  tA2DP_LHDCV5_CIE lhdc_cie;

  if (p_codec_info == nullptr ||
      A2DP_ParseInfoLhdcV5(&lhdc_cie, p_codec_info, false) != A2DP_SUCCESS) {
    return -1;
  }

  switch (lhdc_cie.channelMode) {
    case A2DP_LHDCV5_CHANNEL_MODE_MONO:
    case A2DP_LHDCV5_CHANNEL_MODE_DUAL:
    case A2DP_LHDCV5_CHANNEL_MODE_STEREO:
      return lhdc_cie.channelMode;
    default:
      break;
  }

  return -1;
}

bool A2DP_VendorGetPacketTimestampLhdcV5(UNUSED_ATTR const uint8_t* p_codec_info,
                                         const uint8_t* p_data, uint32_t* p_timestamp) {
  if (p_codec_info == nullptr || p_data == nullptr || p_timestamp == nullptr) {
    return false;
  }

  *p_timestamp = *(const uint32_t*)p_data;
  return true;
}

bool A2DP_VendorBuildCodecHeaderLhdcV5(UNUSED_ATTR const uint8_t* p_codec_info, BT_HDR* p_buf,
                                       uint16_t frames_per_packet) {
  uint8_t* p;

  if (p_codec_info == nullptr || p_buf == nullptr) {
    return false;
  }

  p_buf->offset -= A2DP_LHDC_MPL_HDR_LEN;
  p = (uint8_t*)(p_buf + 1) + p_buf->offset;
  p_buf->len += A2DP_LHDC_MPL_HDR_LEN;

  p[0] = (uint8_t)(frames_per_packet & 0xff);
  p[1] = (uint8_t)((frames_per_packet >> 8) & 0xff);

  return true;
}

std::string A2DP_VendorCodecInfoStringLhdcV5(const uint8_t* p_codec_info) {
  std::stringstream res;
  std::string field;
  tA2DP_STATUS a2dp_status;
  tA2DP_LHDCV5_CIE lhdc_cie;

  if (p_codec_info == nullptr) {
    res << "A2DP_VendorCodecInfoStringLhdcV5 nullptr";
    return res.str();
  }

  a2dp_status = A2DP_ParseInfoLhdcV5(&lhdc_cie, p_codec_info, true);
  if (a2dp_status != A2DP_SUCCESS) {
    res << std::format("A2DP_ParseInfoLhdcV5 fail: 0x{:x}", a2dp_status);
    return res.str();
  }

  res << "\tname: LHDC V5\n";

  field.clear();
  AppendField(&field, lhdc_cie.sampleRate == A2DP_LHDCV5_SAMPLING_FREQ_NS, "NONE");
  AppendField(&field, lhdc_cie.sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_44100, "44100");
  AppendField(&field, lhdc_cie.sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_48000, "48000");
  AppendField(&field, lhdc_cie.sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_96000, "96000");
  AppendField(&field, lhdc_cie.sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_192000, "192000");
  res << std::format("\tsamp_freq: {} (0x{:x})\n", field, lhdc_cie.sampleRate);

  field.clear();
  AppendField(&field, lhdc_cie.bitsPerSample == A2DP_LHDCV5_BIT_FMT_NS, "NONE");
  AppendField(&field, lhdc_cie.bitsPerSample & A2DP_LHDCV5_BIT_FMT_16, "16");
  AppendField(&field, lhdc_cie.bitsPerSample & A2DP_LHDCV5_BIT_FMT_24, "24");
  AppendField(&field, lhdc_cie.bitsPerSample & A2DP_LHDCV5_BIT_FMT_32, "32");
  res << std::format("\tbits_depth: {} bits (0x{:x})\n", field, lhdc_cie.bitsPerSample);

  field.clear();
  AppendField(&field, lhdc_cie.channelMode == A2DP_LHDCV5_CHANNEL_MODE_NS, "NONE");
  AppendField(&field, lhdc_cie.channelMode & A2DP_LHDCV5_CHANNEL_MODE_MONO, "Mono");
  AppendField(&field, lhdc_cie.channelMode & A2DP_LHDCV5_CHANNEL_MODE_DUAL, "Dual");
  AppendField(&field, lhdc_cie.channelMode & A2DP_LHDCV5_CHANNEL_MODE_STEREO, "Stereo");
  res << std::format("\tch_mode: {} (0x{:x})\n", field, lhdc_cie.channelMode);

  field.clear();
  AppendField(&field, lhdc_cie.version == A2DP_LHDCV5_VER_NS, "NONE");
  AppendField(&field, lhdc_cie.version == A2DP_LHDCV5_VER_1, "LHDC V5 Ver1");
  res << std::format("\tversion: {} (0x{:x})\n", field, lhdc_cie.version);

  field.clear();
  AppendField(&field,
              (lhdc_cie.maxTargetBitrate & A2DP_LHDCV5_MAX_BIT_RATE_MASK) ==
                      A2DP_LHDCV5_MAX_BIT_RATE_1000K,
              "1000Kbps");
  AppendField(&field,
              (lhdc_cie.maxTargetBitrate & A2DP_LHDCV5_MAX_BIT_RATE_MASK) ==
                      A2DP_LHDCV5_MAX_BIT_RATE_900K,
              "900Kbps");
  AppendField(&field,
              (lhdc_cie.maxTargetBitrate & A2DP_LHDCV5_MAX_BIT_RATE_MASK) ==
                      A2DP_LHDCV5_MAX_BIT_RATE_500K,
              "500Kbps");
  AppendField(&field,
              (lhdc_cie.maxTargetBitrate & A2DP_LHDCV5_MAX_BIT_RATE_MASK) ==
                      A2DP_LHDCV5_MAX_BIT_RATE_400K,
              "400Kbps");
  res << std::format("\tMax target-rate: {} (0x{:x})\n", field,
                     lhdc_cie.maxTargetBitrate & A2DP_LHDCV5_MAX_BIT_RATE_MASK);

  field.clear();
  AppendField(&field,
              (lhdc_cie.minTargetBitrate & A2DP_LHDCV5_MIN_BIT_RATE_MASK) ==
                      A2DP_LHDCV5_MIN_BIT_RATE_400K,
              "400Kbps");
  AppendField(&field,
              (lhdc_cie.minTargetBitrate & A2DP_LHDCV5_MIN_BIT_RATE_MASK) ==
                      A2DP_LHDCV5_MIN_BIT_RATE_256K,
              "256Kbps");
  AppendField(&field,
              (lhdc_cie.minTargetBitrate & A2DP_LHDCV5_MIN_BIT_RATE_MASK) ==
                      A2DP_LHDCV5_MIN_BIT_RATE_160K,
              "160Kbps");
  AppendField(&field,
              (lhdc_cie.minTargetBitrate & A2DP_LHDCV5_MIN_BIT_RATE_MASK) ==
                      A2DP_LHDCV5_MIN_BIT_RATE_64K,
              "64Kbps");
  res << std::format("\tMin target-rate: {} (0x{:x})\n", field,
                     lhdc_cie.minTargetBitrate & A2DP_LHDCV5_MIN_BIT_RATE_MASK);

  return res.str();
}

const tA2DP_ENCODER_INTERFACE* A2DP_VendorGetEncoderInterfaceLhdcV5(const uint8_t* p_codec_info) {
  if (p_codec_info == nullptr || !A2DP_IsCodecValidLhdcV5(p_codec_info)) {
    return nullptr;
  }
  return &a2dp_encoder_interface_lhdcv5;
}

bool A2DP_VendorAdjustCodecLhdcV5(uint8_t* p_codec_info) {
  tA2DP_LHDCV5_CIE cfg_cie;
  if (p_codec_info == nullptr) {
    return false;
  }
  return A2DP_ParseInfoLhdcV5(&cfg_cie, p_codec_info, true) == A2DP_SUCCESS;
}

bool A2DP_VendorInitCodecConfigLhdcV5(AvdtpSepConfig* p_cfg) {
  if (p_cfg == nullptr) {
    return false;
  }

  if (A2DP_BuildInfoLhdcV5(AVDT_MEDIA_TYPE_AUDIO, &a2dp_lhdcv5_source_caps, p_cfg->codec_info) !=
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

const char* A2DP_VendorCodecIndexStrLhdcV5(void) { return "LHDC V5"; }

btav_a2dp_codec_index_t A2DP_VendorSourceCodecIndexLhdcV5(UNUSED_ATTR const uint8_t* p_codec_info) {
  return BTAV_A2DP_CODEC_INDEX_SOURCE_LHDCV5;
}

A2dpCodecConfigLhdcV5Source::A2dpCodecConfigLhdcV5Source(btav_a2dp_codec_priority_t codec_priority)
    : A2dpCodecConfigLhdcV5Base(BTAV_A2DP_CODEC_INDEX_SOURCE_LHDCV5,
                                A2DP_VendorCodecIndexStrLhdcV5(), codec_priority, true) {
  codec_local_capability_.sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_NONE;
  if (a2dp_lhdcv5_source_caps.sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_44100) {
    codec_local_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_44100;
  }
  if (a2dp_lhdcv5_source_caps.sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_48000) {
    codec_local_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
  }
  if (a2dp_lhdcv5_source_caps.sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_96000) {
    codec_local_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_96000;
  }
  if (a2dp_lhdcv5_source_caps.sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_192000) {
    codec_local_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_192000;
  }

  codec_local_capability_.bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE;
  if (a2dp_lhdcv5_source_caps.bitsPerSample & A2DP_LHDCV5_BIT_FMT_16) {
    codec_local_capability_.bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
  }
  if (a2dp_lhdcv5_source_caps.bitsPerSample & A2DP_LHDCV5_BIT_FMT_24) {
    codec_local_capability_.bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
  }
  if (a2dp_lhdcv5_source_caps.bitsPerSample & A2DP_LHDCV5_BIT_FMT_32) {
    codec_local_capability_.bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32;
  }

  codec_local_capability_.channel_mode = BTAV_A2DP_CODEC_CHANNEL_MODE_NONE;
  if (a2dp_lhdcv5_source_caps.channelMode & A2DP_LHDCV5_CHANNEL_MODE_MONO) {
    codec_local_capability_.channel_mode |= BTAV_A2DP_CODEC_CHANNEL_MODE_MONO;
  }
  if (a2dp_lhdcv5_source_caps.channelMode &
      (A2DP_LHDCV5_CHANNEL_MODE_DUAL | A2DP_LHDCV5_CHANNEL_MODE_STEREO)) {
    codec_local_capability_.channel_mode |= BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO;
  }
}

A2dpCodecConfigLhdcV5Source::~A2dpCodecConfigLhdcV5Source() {}

bool A2dpCodecConfigLhdcV5Source::init() {
  if (!osi_property_get_bool("persist.bluetooth.a2dp.lhdcv5", false)) {
    log::info("LHDCv5 disabled by persist.bluetooth.a2dp.lhdcv5");
    return false;
  }

  if (!A2DP_VendorLoadEncoderLhdcV5()) {
    log::error("cannot load the LHDCv5 encoder");
    return false;
  }

  return true;
}

bool A2dpCodecConfigLhdcV5Source::useRtpHeaderMarkerBit() const { return false; }

static bool select_best_sample_rate(uint8_t sampleRate, tA2DP_LHDCV5_CIE* p_result,
                                    btav_a2dp_codec_config_t* p_codec_config) {
  if (p_codec_config == nullptr || p_result == nullptr) {
    return false;
  }

  if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_48000) {
    p_result->sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_48000;
    p_codec_config->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
    return true;
  }
  if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_44100) {
    p_result->sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_44100;
    p_codec_config->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_44100;
    return true;
  }
  if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_96000) {
    p_result->sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_96000;
    p_codec_config->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_96000;
    return true;
  }
  if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_192000) {
    p_result->sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_192000;
    p_codec_config->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_192000;
    return true;
  }
  return false;
}

static bool select_audio_sample_rate(const btav_a2dp_codec_config_t* p_codec_audio_config,
                                     uint8_t sampleRate, tA2DP_LHDCV5_CIE* p_result,
                                     btav_a2dp_codec_config_t* p_codec_config) {
  if (p_codec_audio_config == nullptr || p_result == nullptr || p_codec_config == nullptr) {
    return false;
  }

  switch (p_codec_audio_config->sample_rate) {
    case BTAV_A2DP_CODEC_SAMPLE_RATE_48000:
      if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_48000) {
        p_result->sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_48000;
        p_codec_config->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
        return true;
      }
      break;
    case BTAV_A2DP_CODEC_SAMPLE_RATE_44100:
      if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_44100) {
        p_result->sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_44100;
        p_codec_config->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_44100;
        return true;
      }
      break;
    case BTAV_A2DP_CODEC_SAMPLE_RATE_96000:
      if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_96000) {
        p_result->sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_96000;
        p_codec_config->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_96000;
        return true;
      }
      break;
    case BTAV_A2DP_CODEC_SAMPLE_RATE_192000:
      if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_192000) {
        p_result->sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_192000;
        p_codec_config->sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_192000;
        return true;
      }
      break;
    default:
      break;
  }
  return false;
}

static bool select_best_bits_per_sample(uint8_t bitsPerSample, tA2DP_LHDCV5_CIE* p_result,
                                        btav_a2dp_codec_config_t* p_codec_config) {
  if (p_result == nullptr || p_codec_config == nullptr) {
    return false;
  }

  if (bitsPerSample & A2DP_LHDCV5_BIT_FMT_24) {
    p_codec_config->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
    p_result->bitsPerSample = A2DP_LHDCV5_BIT_FMT_24;
    return true;
  }
  if (bitsPerSample & A2DP_LHDCV5_BIT_FMT_16) {
    p_codec_config->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
    p_result->bitsPerSample = A2DP_LHDCV5_BIT_FMT_16;
    return true;
  }
  if (bitsPerSample & A2DP_LHDCV5_BIT_FMT_32) {
    p_codec_config->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32;
    p_result->bitsPerSample = A2DP_LHDCV5_BIT_FMT_32;
    return true;
  }
  return false;
}

static bool select_audio_bits_per_sample(const btav_a2dp_codec_config_t* p_codec_audio_config,
                                         uint8_t bitsPerSample, tA2DP_LHDCV5_CIE* p_result,
                                         btav_a2dp_codec_config_t* p_codec_config) {
  if (p_codec_audio_config == nullptr || p_result == nullptr || p_codec_config == nullptr) {
    return false;
  }

  switch (p_codec_audio_config->bits_per_sample) {
    case BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24:
      if (bitsPerSample & A2DP_LHDCV5_BIT_FMT_24) {
        p_codec_config->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
        p_result->bitsPerSample = A2DP_LHDCV5_BIT_FMT_24;
        return true;
      }
      break;
    case BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16:
      if (bitsPerSample & A2DP_LHDCV5_BIT_FMT_16) {
        p_codec_config->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
        p_result->bitsPerSample = A2DP_LHDCV5_BIT_FMT_16;
        return true;
      }
      break;
    case BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32:
      if (bitsPerSample & A2DP_LHDCV5_BIT_FMT_32) {
        p_codec_config->bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32;
        p_result->bitsPerSample = A2DP_LHDCV5_BIT_FMT_32;
        return true;
      }
      break;
    default:
      break;
  }
  return false;
}

static bool A2DP_MaxBitRatetoQualityLevelLhdcV5(uint8_t* mode, uint8_t bitrate) {
  if (mode == nullptr) {
    return false;
  }

  switch (bitrate & A2DP_LHDCV5_MAX_BIT_RATE_MASK) {
    case A2DP_LHDCV5_MAX_BIT_RATE_1000K:
      *mode = A2DP_LHDC_QUALITY_HIGH1;
      return true;
    case A2DP_LHDCV5_MAX_BIT_RATE_900K:
      *mode = A2DP_LHDC_QUALITY_HIGH;
      return true;
    case A2DP_LHDCV5_MAX_BIT_RATE_500K:
      *mode = A2DP_LHDC_QUALITY_MID;
      return true;
    case A2DP_LHDCV5_MAX_BIT_RATE_400K:
      *mode = A2DP_LHDC_QUALITY_LOW;
      return true;
  }
  return false;
}

static bool A2DP_MinBitRatetoQualityLevelLhdcV5(uint8_t* mode, uint8_t bitrate) {
  if (mode == nullptr) {
    return false;
  }

  switch (bitrate & A2DP_LHDCV5_MIN_BIT_RATE_MASK) {
    case A2DP_LHDCV5_MIN_BIT_RATE_400K:
      *mode = A2DP_LHDC_QUALITY_LOW;
      return true;
    case A2DP_LHDCV5_MIN_BIT_RATE_256K:
      *mode = A2DP_LHDC_QUALITY_LOW3;
      return true;
    case A2DP_LHDCV5_MIN_BIT_RATE_160K:
      *mode = A2DP_LHDC_QUALITY_LOW1;
      return true;
    case A2DP_LHDCV5_MIN_BIT_RATE_64K:
      *mode = A2DP_LHDC_QUALITY_LOW0;
      return true;
  }
  return false;
}

tA2DP_STATUS A2dpCodecConfigLhdcV5Base::setCodecConfig(const uint8_t* p_peer_codec_info,
                                                       bool is_capability,
                                                       uint8_t* p_result_codec_config) {
  std::lock_guard<std::recursive_mutex> lock(codec_mutex_);
  tA2DP_LHDCV5_CIE sink_info_cie;
  tA2DP_LHDCV5_CIE result_config_cie;
  uint8_t sampleRate = 0;
  uint8_t bitsPerSample = 0;
  bool hasFeature = false;
  bool hasUserSet = false;
  uint8_t qualityMode = 0;
  uint8_t bitRateQmode = 0;

  const tA2DP_LHDCV5_CIE* p_a2dp_lhdcv5_caps =
          (is_source_) ? &a2dp_lhdcv5_source_caps : &a2dp_lhdcv5_sink_caps;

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

  tA2DP_CODEC_CONFIGS_PACK allCfgPack;
  allCfgPack._codec_config_ = &codec_config_;
  allCfgPack._codec_local_capability_ = &codec_local_capability_;
  allCfgPack._codec_selectable_capability_ = &codec_selectable_capability_;
  allCfgPack._codec_user_config_ = &codec_user_config_;
  allCfgPack._codec_audio_config_ = &codec_audio_config_;

  tA2DP_STATUS status = A2DP_ParseInfoLhdcV5(&sink_info_cie, p_peer_codec_info, is_capability);
  if (status != A2DP_SUCCESS) {
    log::error("can't parse peer's Sink capabilities: error = {}", status);
    goto fail;
  }

  memset(&result_config_cie, 0, sizeof(result_config_cie));
  result_config_cie.vendorId = p_a2dp_lhdcv5_caps->vendorId;
  result_config_cie.codecId = p_a2dp_lhdcv5_caps->codecId;
  result_config_cie.version = sink_info_cie.version;

  sampleRate = p_a2dp_lhdcv5_caps->sampleRate & sink_info_cie.sampleRate;
  codec_config_.sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_NONE;
  switch (codec_user_config_.sample_rate) {
    case BTAV_A2DP_CODEC_SAMPLE_RATE_44100:
      if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_44100) {
        result_config_cie.sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_44100;
        codec_config_.sample_rate = codec_user_config_.sample_rate;
      }
      break;
    case BTAV_A2DP_CODEC_SAMPLE_RATE_48000:
      if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_48000) {
        result_config_cie.sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_48000;
        codec_config_.sample_rate = codec_user_config_.sample_rate;
      }
      break;
    case BTAV_A2DP_CODEC_SAMPLE_RATE_96000:
      if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_96000) {
        result_config_cie.sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_96000;
        codec_config_.sample_rate = codec_user_config_.sample_rate;
      }
      break;
    case BTAV_A2DP_CODEC_SAMPLE_RATE_192000:
      if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_192000) {
        result_config_cie.sampleRate = A2DP_LHDCV5_SAMPLING_FREQ_192000;
        codec_config_.sample_rate = codec_user_config_.sample_rate;
      }
      break;
    default:
      codec_config_.sample_rate = BTAV_A2DP_CODEC_SAMPLE_RATE_NONE;
      break;
  }

  do {
    if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_44100) {
      codec_selectable_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_44100;
    }
    if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_48000) {
      codec_selectable_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
    }
    if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_96000) {
      codec_selectable_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_96000;
    }
    if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_192000) {
      codec_selectable_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_192000;
    }

    if (codec_config_.sample_rate != BTAV_A2DP_CODEC_SAMPLE_RATE_NONE) {
      break;
    }
    if (select_audio_sample_rate(&codec_audio_config_, sampleRate, &result_config_cie,
                                 &codec_config_)) {
      break;
    }
    if (select_best_sample_rate(
                a2dp_lhdcv5_source_default_caps.sampleRate & sink_info_cie.sampleRate,
                &result_config_cie, &codec_config_)) {
      break;
    }
    if (select_best_sample_rate(sampleRate, &result_config_cie, &codec_config_)) {
      break;
    }
  } while (false);

  if (codec_config_.sample_rate == BTAV_A2DP_CODEC_SAMPLE_RATE_NONE) {
    status = A2DP_NOT_SUPPORTED_SAMPLING_FREQUENCY;
    goto fail;
  }
  codec_user_config_.sample_rate = codec_config_.sample_rate;

  bitsPerSample = p_a2dp_lhdcv5_caps->bitsPerSample & sink_info_cie.bitsPerSample;
  codec_config_.bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE;
  switch (codec_user_config_.bits_per_sample) {
    case BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16:
      if (bitsPerSample & A2DP_LHDCV5_BIT_FMT_16) {
        result_config_cie.bitsPerSample = A2DP_LHDCV5_BIT_FMT_16;
        codec_config_.bits_per_sample = codec_user_config_.bits_per_sample;
      }
      break;
    case BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24:
      if (bitsPerSample & A2DP_LHDCV5_BIT_FMT_24) {
        result_config_cie.bitsPerSample = A2DP_LHDCV5_BIT_FMT_24;
        codec_config_.bits_per_sample = codec_user_config_.bits_per_sample;
      }
      break;
    case BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32:
      if (bitsPerSample & A2DP_LHDCV5_BIT_FMT_32) {
        result_config_cie.bitsPerSample = A2DP_LHDCV5_BIT_FMT_32;
        codec_config_.bits_per_sample = codec_user_config_.bits_per_sample;
      }
      break;
    default:
      codec_config_.bits_per_sample = BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE;
      break;
  }

  do {
    if (bitsPerSample & A2DP_LHDCV5_BIT_FMT_16) {
      codec_selectable_capability_.bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
    }
    if (bitsPerSample & A2DP_LHDCV5_BIT_FMT_24) {
      codec_selectable_capability_.bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
    }
    if (bitsPerSample & A2DP_LHDCV5_BIT_FMT_32) {
      codec_selectable_capability_.bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32;
    }

    if (codec_config_.bits_per_sample != BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE) {
      break;
    }
    if (select_audio_bits_per_sample(&codec_audio_config_, bitsPerSample, &result_config_cie,
                                     &codec_config_)) {
      break;
    }
    if (select_best_bits_per_sample(
                a2dp_lhdcv5_source_default_caps.bitsPerSample & sink_info_cie.bitsPerSample,
                &result_config_cie, &codec_config_)) {
      break;
    }
    if (select_best_bits_per_sample(bitsPerSample, &result_config_cie, &codec_config_)) {
      break;
    }
  } while (false);

  if (codec_config_.bits_per_sample == BTAV_A2DP_CODEC_BITS_PER_SAMPLE_NONE) {
    status = A2DP_NOT_SUPPORTED_BIT_RATE;
    goto fail;
  }
  codec_user_config_.bits_per_sample = codec_config_.bits_per_sample;

  codec_user_config_.channel_mode = BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO;
  codec_selectable_capability_.channel_mode = BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO;
  codec_config_.channel_mode = BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO;
  result_config_cie.channelMode = A2DP_LHDCV5_CHANNEL_MODE_STEREO;

  result_config_cie.frameLenType = sink_info_cie.frameLenType;
  result_config_cie.maxTargetBitrate = sink_info_cie.maxTargetBitrate;
  result_config_cie.minTargetBitrate = sink_info_cie.minTargetBitrate;

  if ((codec_user_config_.codec_specific_3 & A2DP_LHDC_VENDOR_FEATURE_MASK) !=
      A2DP_LHDCV5_FEATURE_MAGIC_NUM) {
    codec_user_config_.codec_specific_3 = A2DP_LHDCV5_FEATURE_MAGIC_NUM;
    hasUserSet = A2DP_IsFeatureInCodecConfigLhdcV5(&allCfgPack, LHDCV5_FEATURE_CODE_LL);
    A2DP_UpdateFeatureToA2dpConfigLhdcV5(&allCfgPack, LHDCV5_FEATURE_CODE_LL,
                                         A2DP_LHDC_TO_A2DP_CODEC_USER_, hasUserSet);
  }

  if ((codec_user_config_.codec_specific_1 & A2DP_LHDC_VENDOR_CMD_MASK) !=
      A2DP_LHDC_QUALITY_MAGIC_NUM) {
    codec_user_config_.codec_specific_1 &= ~(A2DP_LHDC_VENDOR_CMD_MASK | A2DP_LHDC_QUALITY_MASK);
    codec_user_config_.codec_specific_1 |= (A2DP_LHDC_QUALITY_MAGIC_NUM | A2DP_LHDC_QUALITY_ABR);
  }
  qualityMode = (uint8_t)codec_user_config_.codec_specific_1 & A2DP_LHDC_QUALITY_MASK;

  {
    hasFeature = (p_a2dp_lhdcv5_caps->hasFeatureLL & sink_info_cie.hasFeatureLL);
    result_config_cie.hasFeatureLL = false;
    hasUserSet = A2DP_IsFeatureInUserConfigLhdcV5(&allCfgPack, LHDCV5_FEATURE_CODE_LL);
    A2DP_UpdateFeatureToA2dpConfigLhdcV5(
            &allCfgPack, LHDCV5_FEATURE_CODE_LL,
            A2DP_LHDC_TO_A2DP_CODEC_CONFIG_ | A2DP_LHDC_TO_A2DP_CODEC_CAP_ |
                    A2DP_LHDC_TO_A2DP_CODEC_SELECT_CAP_ | A2DP_LHDC_TO_A2DP_CODEC_USER_,
            false);
    if (hasFeature && hasUserSet) {
      result_config_cie.hasFeatureLL = true;
      A2DP_UpdateFeatureToA2dpConfigLhdcV5(&allCfgPack, LHDCV5_FEATURE_CODE_LL,
                                           A2DP_LHDC_TO_A2DP_CODEC_CAP_ |
                                                   A2DP_LHDC_TO_A2DP_CODEC_SELECT_CAP_ |
                                                   A2DP_LHDC_TO_A2DP_CODEC_USER_,
                                           true);
    }
  }

  codec_user_config_.codec_specific_1 &= ~(A2DP_LHDC_PEER_MAX_BITRATE_MASK);
  switch (result_config_cie.maxTargetBitrate) {
    case A2DP_LHDCV5_MAX_BIT_RATE_400K:
      codec_user_config_.codec_specific_1 |= (A2DP_LHDCV5_MAX_BIT_RATE_400K << 4);
      break;
    case A2DP_LHDCV5_MAX_BIT_RATE_500K:
      codec_user_config_.codec_specific_1 |= (A2DP_LHDCV5_MAX_BIT_RATE_500K << 4);
      break;
    case A2DP_LHDCV5_MAX_BIT_RATE_900K:
      codec_user_config_.codec_specific_1 |= (A2DP_LHDCV5_MAX_BIT_RATE_900K << 4);
      break;
    case A2DP_LHDCV5_MAX_BIT_RATE_1000K:
      codec_user_config_.codec_specific_1 |= (A2DP_LHDCV5_MAX_BIT_RATE_1000K << 4);
      break;
  }

  codec_user_config_.codec_specific_1 &= ~(A2DP_LHDC_PEER_MIN_BITRATE_MASK);
  switch (result_config_cie.minTargetBitrate) {
    case A2DP_LHDCV5_MIN_BIT_RATE_64K:
      codec_user_config_.codec_specific_1 |= (A2DP_LHDCV5_MIN_BIT_RATE_64K << 12);
      break;
    case A2DP_LHDCV5_MIN_BIT_RATE_160K:
      codec_user_config_.codec_specific_1 |= (A2DP_LHDCV5_MIN_BIT_RATE_160K << 12);
      break;
    case A2DP_LHDCV5_MIN_BIT_RATE_256K:
      codec_user_config_.codec_specific_1 |= (A2DP_LHDCV5_MIN_BIT_RATE_256K << 12);
      break;
    case A2DP_LHDCV5_MIN_BIT_RATE_400K:
      codec_user_config_.codec_specific_1 |= (A2DP_LHDCV5_MIN_BIT_RATE_400K << 12);
      break;
  }

  if (qualityMode != A2DP_LHDC_QUALITY_ABR) {
    if (!A2DP_MaxBitRatetoQualityLevelLhdcV5(&bitRateQmode, result_config_cie.maxTargetBitrate)) {
      status = AVDTP_UNSUPPORTED_CONFIGURATION;
      goto fail;
    }
    if (qualityMode > bitRateQmode) {
      codec_user_config_.codec_specific_1 &= ~(A2DP_LHDC_VENDOR_CMD_MASK | A2DP_LHDC_QUALITY_MASK);
      codec_user_config_.codec_specific_1 |= (A2DP_LHDC_QUALITY_MAGIC_NUM | bitRateQmode);
      qualityMode = bitRateQmode;
    }

    if (!A2DP_MinBitRatetoQualityLevelLhdcV5(&bitRateQmode, result_config_cie.minTargetBitrate)) {
      status = AVDTP_UNSUPPORTED_CONFIGURATION;
      goto fail;
    }
    if (qualityMode < bitRateQmode) {
      codec_user_config_.codec_specific_1 &= ~(A2DP_LHDC_VENDOR_CMD_MASK | A2DP_LHDC_QUALITY_MASK);
      codec_user_config_.codec_specific_1 |= (A2DP_LHDC_QUALITY_MAGIC_NUM | bitRateQmode);
      qualityMode = bitRateQmode;
    }

    if (result_config_cie.sampleRate == A2DP_LHDCV5_SAMPLING_FREQ_96000 ||
        result_config_cie.sampleRate == A2DP_LHDCV5_SAMPLING_FREQ_192000) {
      if (qualityMode < A2DP_LHDC_QUALITY_LOW3) {
        codec_user_config_.codec_specific_1 &=
                ~(A2DP_LHDC_VENDOR_CMD_MASK | A2DP_LHDC_QUALITY_MASK);
        codec_user_config_.codec_specific_1 |=
                (A2DP_LHDC_QUALITY_MAGIC_NUM | A2DP_LHDC_QUALITY_LOW3);
        qualityMode = A2DP_LHDC_QUALITY_LOW3;
      }
    }

    if (result_config_cie.sampleRate == A2DP_LHDCV5_SAMPLING_FREQ_44100 ||
        result_config_cie.sampleRate == A2DP_LHDCV5_SAMPLING_FREQ_48000) {
      if (qualityMode >= A2DP_LHDC_QUALITY_HIGH1 && qualityMode != A2DP_LHDC_QUALITY_ABR) {
        codec_user_config_.codec_specific_1 &=
                ~(A2DP_LHDC_VENDOR_CMD_MASK | A2DP_LHDC_QUALITY_MASK);
        codec_user_config_.codec_specific_1 |=
                (A2DP_LHDC_QUALITY_MAGIC_NUM | A2DP_LHDC_QUALITY_HIGH);
        qualityMode = A2DP_LHDC_QUALITY_HIGH;
      }
    }
  }

  if (A2DP_BuildInfoLhdcV5(AVDT_MEDIA_TYPE_AUDIO, &result_config_cie, p_result_codec_config) !=
      A2DP_SUCCESS) {
    status = AVDTP_UNSUPPORTED_CONFIGURATION;
    goto fail;
  }

  if (codec_user_config_.codec_specific_1 != 0) {
    codec_config_.codec_specific_1 = codec_user_config_.codec_specific_1;
  }
  if (codec_user_config_.codec_specific_2 != 0) {
    codec_config_.codec_specific_2 = codec_user_config_.codec_specific_2;
  }
  if (codec_user_config_.codec_specific_3 != 0) {
    codec_config_.codec_specific_3 = codec_user_config_.codec_specific_3;
  }
  if (codec_user_config_.codec_specific_4 != 0) {
    codec_config_.codec_specific_4 = codec_user_config_.codec_specific_4;
  }

  if (is_capability) {
    status = A2DP_BuildInfoLhdcV5(AVDT_MEDIA_TYPE_AUDIO, &sink_info_cie, ota_codec_peer_capability_);
  } else {
    status = A2DP_BuildInfoLhdcV5(AVDT_MEDIA_TYPE_AUDIO, &sink_info_cie, ota_codec_peer_config_);
  }
  log::assert_that(status == A2DP_SUCCESS, "assert failed: status == A2DP_SUCCESS");

  status = A2DP_BuildInfoLhdcV5(AVDT_MEDIA_TYPE_AUDIO, &result_config_cie, ota_codec_config_);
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

bool A2dpCodecConfigLhdcV5Base::setPeerCodecCapabilities(const uint8_t* p_peer_codec_capabilities) {
  std::lock_guard<std::recursive_mutex> lock(codec_mutex_);
  tA2DP_LHDCV5_CIE peer_info_cie;
  uint8_t sampleRate;
  uint8_t bits_per_sample;
  tA2DP_STATUS status;
  const tA2DP_LHDCV5_CIE* p_a2dp_lhdcv5_caps =
          (is_source_) ? &a2dp_lhdcv5_source_caps : &a2dp_lhdcv5_sink_caps;

  btav_a2dp_codec_config_t saved_codec_selectable_capability = codec_selectable_capability_;
  uint8_t saved_ota_codec_peer_capability[AVDT_CODEC_SIZE];
  memcpy(saved_ota_codec_peer_capability, ota_codec_peer_capability_,
         sizeof(ota_codec_peer_capability_));

  if (p_peer_codec_capabilities == nullptr) {
    goto fail;
  }

  status = A2DP_ParseInfoLhdcV5(&peer_info_cie, p_peer_codec_capabilities, true);
  if (status != A2DP_SUCCESS) {
    goto fail;
  }

  sampleRate = p_a2dp_lhdcv5_caps->sampleRate & peer_info_cie.sampleRate;
  if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_44100) {
    codec_selectable_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_44100;
  }
  if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_48000) {
    codec_selectable_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_48000;
  }
  if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_96000) {
    codec_selectable_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_96000;
  }
  if (sampleRate & A2DP_LHDCV5_SAMPLING_FREQ_192000) {
    codec_selectable_capability_.sample_rate |= BTAV_A2DP_CODEC_SAMPLE_RATE_192000;
  }

  bits_per_sample = p_a2dp_lhdcv5_caps->bitsPerSample & peer_info_cie.bitsPerSample;
  if (bits_per_sample & A2DP_LHDCV5_BIT_FMT_16) {
    codec_selectable_capability_.bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_16;
  }
  if (bits_per_sample & A2DP_LHDCV5_BIT_FMT_24) {
    codec_selectable_capability_.bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_24;
  }
  if (bits_per_sample & A2DP_LHDCV5_BIT_FMT_32) {
    codec_selectable_capability_.bits_per_sample |= BTAV_A2DP_CODEC_BITS_PER_SAMPLE_32;
  }

  codec_selectable_capability_.channel_mode = BTAV_A2DP_CODEC_CHANNEL_MODE_STEREO;

  status = A2DP_BuildInfoLhdcV5(AVDT_MEDIA_TYPE_AUDIO, &peer_info_cie, ota_codec_peer_capability_);
  log::assert_that(status == A2DP_SUCCESS, "assert failed: status == A2DP_SUCCESS");
  return true;

fail:
  codec_selectable_capability_ = saved_codec_selectable_capability;
  memcpy(ota_codec_peer_capability_, saved_ota_codec_peer_capability,
         sizeof(ota_codec_peer_capability_));
  return false;
}

bool A2DP_VendorGetMaxBitRateLhdcV5(uint32_t* retval, const uint8_t* p_codec_info) {
  tA2DP_LHDCV5_CIE lhdc_cie;
  if (p_codec_info == nullptr || retval == nullptr ||
      A2DP_ParseInfoLhdcV5(&lhdc_cie, p_codec_info, true) != A2DP_SUCCESS) {
    return false;
  }

  switch (lhdc_cie.maxTargetBitrate) {
    case A2DP_LHDCV5_MAX_BIT_RATE_1000K:
      *retval = (uint32_t)A2DP_LHDC_QUALITY_HIGH1;
      return true;
    case A2DP_LHDCV5_MAX_BIT_RATE_900K:
      *retval = (uint32_t)A2DP_LHDC_QUALITY_HIGH;
      return true;
    case A2DP_LHDCV5_MAX_BIT_RATE_500K:
      *retval = (uint32_t)A2DP_LHDC_QUALITY_MID;
      return true;
    case A2DP_LHDCV5_MAX_BIT_RATE_400K:
      *retval = (uint32_t)A2DP_LHDC_QUALITY_LOW;
      return true;
  }
  return false;
}

bool A2DP_VendorGetMinBitRateLhdcV5(uint32_t* retval, const uint8_t* p_codec_info) {
  tA2DP_LHDCV5_CIE lhdc_cie;
  if (p_codec_info == nullptr || retval == nullptr ||
      A2DP_ParseInfoLhdcV5(&lhdc_cie, p_codec_info, true) != A2DP_SUCCESS) {
    return false;
  }

  switch (lhdc_cie.minTargetBitrate) {
    case A2DP_LHDCV5_MIN_BIT_RATE_400K:
      *retval = (uint32_t)A2DP_LHDC_QUALITY_LOW;
      return true;
    case A2DP_LHDCV5_MIN_BIT_RATE_256K:
      *retval = (uint32_t)A2DP_LHDC_QUALITY_LOW3;
      return true;
    case A2DP_LHDCV5_MIN_BIT_RATE_160K:
      *retval = (uint32_t)A2DP_LHDC_QUALITY_LOW1;
      return true;
    case A2DP_LHDCV5_MIN_BIT_RATE_64K:
      *retval = (uint32_t)A2DP_LHDC_QUALITY_LOW0;
      return true;
  }
  return false;
}

bool A2DP_VendorGetVersionLhdcV5(uint32_t* retval, const uint8_t* p_codec_info) {
  tA2DP_LHDCV5_CIE lhdc_cie;
  if (p_codec_info == nullptr || retval == nullptr ||
      A2DP_ParseInfoLhdcV5(&lhdc_cie, p_codec_info, false) != A2DP_SUCCESS) {
    return false;
  }
  *retval = (uint32_t)lhdc_cie.version;
  return true;
}

bool A2DP_VendorGetBitPerSampleLhdcV5(uint8_t* retval, const uint8_t* p_codec_info) {
  tA2DP_LHDCV5_CIE lhdc_cie;
  if (p_codec_info == nullptr || retval == nullptr ||
      A2DP_ParseInfoLhdcV5(&lhdc_cie, p_codec_info, false) != A2DP_SUCCESS) {
    return false;
  }
  *retval = (uint8_t)lhdc_cie.bitsPerSample;
  return true;
}

bool A2DP_VendorHasLLFlagLhdcV5(uint8_t* retval, const uint8_t* p_codec_info) {
  tA2DP_LHDCV5_CIE lhdc_cie;
  if (p_codec_info == nullptr || retval == nullptr ||
      A2DP_ParseInfoLhdcV5(&lhdc_cie, p_codec_info, false) != A2DP_SUCCESS) {
    return false;
  }
  *retval = lhdc_cie.hasFeatureLL ? 1 : 0;
  return true;
}
