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
// A2DP Codec API for LHDCV5
//

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "a2dp_codec_api.h"
#include "a2dp_constants.h"
#include "a2dp_vendor_lhdcv5_constants.h"
#include "avdt_api.h"
#include "stack/include/bt_hdr.h"

class A2dpCodecConfigLhdcV5Base : public A2dpCodecConfig {
protected:
  A2dpCodecConfigLhdcV5Base(btav_a2dp_codec_index_t codec_index, const std::string& name,
                            btav_a2dp_codec_priority_t codec_priority, bool is_source)
      : A2dpCodecConfig(codec_index, bluetooth::a2dp::CodecId::LHDCV5, name, codec_priority),
        is_source_(is_source) {}
  tA2DP_STATUS setCodecConfig(const uint8_t* p_peer_codec_info, bool is_capability,
                              uint8_t* p_result_codec_config) override;
  bool setPeerCodecCapabilities(const uint8_t* p_peer_codec_capabilities) override;

private:
  bool is_source_;  // True if local is Source
};

class A2dpCodecConfigLhdcV5Source : public A2dpCodecConfigLhdcV5Base {
public:
  A2dpCodecConfigLhdcV5Source(btav_a2dp_codec_priority_t codec_priority);
  virtual ~A2dpCodecConfigLhdcV5Source();

  bool init() override;

private:
  bool useRtpHeaderMarkerBit() const override;
  void debug_codec_dump(int fd) override;
};

bool A2DP_IsCodecValidLhdcV5(const uint8_t* p_codec_info);

bool A2DP_VendorUsesRtpHeaderLhdcV5(bool content_protection_enabled, const uint8_t* p_codec_info);

const char* A2DP_VendorCodecNameLhdcV5(const uint8_t* p_codec_info);

const char* A2DP_VendorCodecIndexStrLhdcV5(void);

btav_a2dp_codec_index_t A2DP_VendorSourceCodecIndexLhdcV5(const uint8_t* p_codec_info);

bool A2DP_VendorCodecTypeEqualsLhdcV5(const uint8_t* p_codec_info_a, const uint8_t* p_codec_info_b);

bool A2DP_VendorCodecEqualsLhdcV5(const uint8_t* p_codec_info_a, const uint8_t* p_codec_info_b);

int A2DP_VendorGetBitRateLhdcV5(const uint8_t* p_codec_info);

int A2DP_VendorGetTrackSampleRateLhdcV5(const uint8_t* p_codec_info);

int A2DP_VendorGetTrackBitsPerSampleLhdcV5(const uint8_t* p_codec_info);

int A2DP_VendorGetTrackChannelCountLhdcV5(const uint8_t* p_codec_info);

int A2DP_VendorGetChannelModeCodeLhdcV5(const uint8_t* p_codec_info);

bool A2DP_VendorGetPacketTimestampLhdcV5(const uint8_t* p_codec_info, const uint8_t* p_data,
                                         uint32_t* p_timestamp);

bool A2DP_VendorBuildCodecHeaderLhdcV5(const uint8_t* p_codec_info, BT_HDR* p_buf,
                                       uint16_t frames_per_packet);

std::string A2DP_VendorCodecInfoStringLhdcV5(const uint8_t* p_codec_info);

bool A2DP_VendorGetMaxBitRateLhdcV5(uint32_t* retval, const uint8_t* p_codec_info);
bool A2DP_VendorGetMinBitRateLhdcV5(uint32_t* retval, const uint8_t* p_codec_info);
bool A2DP_VendorGetVersionLhdcV5(uint32_t* retval, const uint8_t* p_codec_info);
bool A2DP_VendorGetBitPerSampleLhdcV5(uint8_t* retval, const uint8_t* p_codec_info);
bool A2DP_VendorHasLLFlagLhdcV5(uint8_t* retval, const uint8_t* p_codec_info);

const tA2DP_ENCODER_INTERFACE* A2DP_VendorGetEncoderInterfaceLhdcV5(const uint8_t* p_codec_info);

bool A2DP_VendorAdjustCodecLhdcV5(uint8_t* p_codec_info);

bool A2DP_VendorInitCodecConfigLhdcV5(AvdtpSepConfig* p_cfg);

bool A2DP_IsVendorSinkCodecSupportedLhdcV5(const uint8_t* p_codec_info);
