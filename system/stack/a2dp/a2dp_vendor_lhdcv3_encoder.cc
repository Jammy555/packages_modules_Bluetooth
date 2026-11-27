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

#include "stack/include/a2dp_vendor_lhdcv3_encoder.h"

#include <bluetooth/log.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>

#include "btif/include/btif_a2dp_sharing.h"
#include "common/time_util.h"
#include "osi/include/allocator.h"
#include "stack/include/a2dp_vendor_lhdcv3.h"
#include "stack/include/a2dp_vendor_lhdcv3_constants.h"

using namespace bluetooth;

// Weak default definition in case stack is compiled in isolated tests without btif
__attribute__((weak)) bool btif_a2dp_sharing_is_active(void) { return false; }

#define A2DP_LHDCV3_ENCODER_SHORT_INTERVAL_MS 10
#define A2DP_LHDCV3_ENCODER_INTERVAL_MS 20

#if (BTA_AV_CO_CP_SCMS_T == TRUE)
#define A2DP_LHDCV3_OFFSET (AVDT_MEDIA_OFFSET + A2DP_LHDC_MPL_HDR_LEN + 1)
#else
#define A2DP_LHDCV3_OFFSET (AVDT_MEDIA_OFFSET + A2DP_LHDC_MPL_HDR_LEN)
#endif

static constexpr int kMaxLhdcV3EncoderSlots = 2;
static constexpr uint32_t kMaxLhdcV3SampleFrame = 512;

static const char* LHDCV3_DSP_LIB_PATHS[] = {
        "/system_ext/lib64/liblhdc.so",
        "/system/lib64/liblhdc.so",
        "liblhdc.so",
};

static const char* LHDCV3_ENC_LIB_PATHS[] = {
        "/system_ext/lib64/liblhdcBT_enc.so",
        "/system/lib64/liblhdcBT_enc.so",
        "liblhdcBT_enc.so",
};

typedef void* (*tLHDCV3_GET_HANDLE)(uint32_t version);
typedef void (*tLHDCV3_FREE_HANDLE)(void* handle);
typedef int32_t (*tLHDCV3_INIT_ENCODER)(void* handle, uint32_t freq, uint32_t bits,
                                        uint32_t bitrate_inx, uint32_t dual_channel,
                                        uint32_t need_padding, uint32_t mtu, uint32_t interval);
typedef int32_t (*tLHDCV3_GET_BLOCK_SIZE)(void* handle);
typedef int32_t (*tLHDCV3_ENCODE_V3)(void* handle, void* in_pcm, uint8_t* out_buf,
                                     uint32_t* written, uint32_t* out_frames);
typedef int32_t (*tLHDCV3_SET_BITRATE)(void* handle, uint32_t bitrate_inx);
typedef int32_t (*tLHDCV3_SET_MAX_BITRATE)(void* handle, uint32_t max_bitrate_inx);
typedef int32_t (*tLHDCV3_SET_MIN_BITRATE_LIMIT)(void* handle, bool has_limit);
typedef int32_t (*tLHDCV3_GET_BITRATE)(void* handle);
typedef int32_t (*tLHDCV3_ADJUST_BITRATE)(void* handle, size_t queueLen);

static void* lhdcv3_dsp_lib_handle = nullptr;
static void* lhdcv3_enc_lib_handle = nullptr;

static tLHDCV3_GET_HANDLE lhdcv3_get_handle_func = nullptr;
static tLHDCV3_FREE_HANDLE lhdcv3_free_handle_func = nullptr;
static tLHDCV3_INIT_ENCODER lhdcv3_init_encoder_func = nullptr;
static tLHDCV3_GET_BLOCK_SIZE lhdcv3_get_block_size_func = nullptr;
static tLHDCV3_ENCODE_V3 lhdcv3_encode_v3_func = nullptr;
static tLHDCV3_SET_BITRATE lhdcv3_set_bitrate_func = nullptr;
static tLHDCV3_SET_MAX_BITRATE lhdcv3_set_max_bitrate_func = nullptr;
static tLHDCV3_SET_MIN_BITRATE_LIMIT lhdcv3_set_min_bitrate_limit_func = nullptr;
static tLHDCV3_GET_BITRATE lhdcv3_get_bitrate_func = nullptr;
static tLHDCV3_ADJUST_BITRATE lhdcv3_adjust_bitrate_func = nullptr;

typedef struct {
  tA2DP_SAMPLE_RATE sample_rate;
  uint32_t bits_per_sample;
  uint32_t quality_mode_index;
  uint32_t max_target_bitrate;
  uint8_t isLLEnabled;
  uint8_t hasMinBitrateLimit;
} tA2DP_LHDCV3_ENCODER_PARAMS;

typedef struct {
  uint32_t counter;
  uint32_t bytes_per_tick;
  uint64_t last_frame_us;
} tA2DP_LHDCV3_FEEDING_STATE;

typedef struct {
  uint32_t media_read_total_expected_packets;
  uint32_t media_read_total_expected_reads_count;
  uint32_t media_read_total_expected_read_bytes;
  uint32_t media_read_total_dropped_packets;
  uint32_t media_read_total_actual_reads_count;
  uint32_t media_read_total_actual_read_bytes;
} a2dp_lhdcv3_encoder_stats_t;

typedef struct {
  a2dp_source_read_callback_t read_callback;
  a2dp_source_enqueue_callback_t enqueue_callback;
  uint32_t TxAaMtuSize;
  size_t TxQueueLength;

  bool use_SCMS_T;
  bool is_peer_edr;
  bool peer_supports_3mbps;
  uint16_t peer_mtu;
  uint32_t timestamp;

  void* lhdc_handle;
  bool has_lhdc_handle;

  tA2DP_FEEDING_PARAMS feeding_params;
  tA2DP_LHDCV3_ENCODER_PARAMS lhdc_encoder_params;
  tA2DP_LHDCV3_FEEDING_STATE lhdc_feeding_state;

  a2dp_lhdcv3_encoder_stats_t stats;
  uint32_t buf_seq;
  uint32_t bytes_read;
} tA2DP_LHDCV3_ENCODER_CB;

// Dual-A2DP Audio Sharing maintains two independent encoder states (slot 0 and slot 1)
static tA2DP_LHDCV3_ENCODER_CB a2dp_lhdcv3_encoder_slots[kMaxLhdcV3EncoderSlots];
static int a2dp_lhdcv3_active_slot = 0;
#define a2dp_lhdc_encoder_cb (a2dp_lhdcv3_encoder_slots[a2dp_lhdcv3_active_slot])

static void a2dp_vendor_lhdcv3_encoder_update(uint16_t peer_mtu, A2dpCodecConfig* a2dp_codec_config,
                                              bool* p_restart_input, bool* p_restart_output,
                                              bool* p_config_updated);

static void reset_lib_ptrs() {
  lhdcv3_get_handle_func = nullptr;
  lhdcv3_free_handle_func = nullptr;
  lhdcv3_init_encoder_func = nullptr;
  lhdcv3_get_block_size_func = nullptr;
  lhdcv3_encode_v3_func = nullptr;
  lhdcv3_set_bitrate_func = nullptr;
  lhdcv3_set_max_bitrate_func = nullptr;
  lhdcv3_set_min_bitrate_limit_func = nullptr;
  lhdcv3_get_bitrate_func = nullptr;
  lhdcv3_adjust_bitrate_func = nullptr;
}

void a2dp_vendor_lhdcv3_encoder_select_slot(int slot) {
  if (slot < 0 || slot >= kMaxLhdcV3EncoderSlots) {
    log::warn("invalid LHDCv3 encoder slot {}, ignoring", slot);
    return;
  }
  a2dp_lhdcv3_active_slot = slot;
}

bool A2DP_VendorLoadEncoderLhdcV3(void) {
  if (lhdcv3_enc_lib_handle != nullptr) {
    return true;
  }

  memset(a2dp_lhdcv3_encoder_slots, 0, sizeof(a2dp_lhdcv3_encoder_slots));
  a2dp_lhdcv3_active_slot = 0;

  for (const char* path : LHDCV3_DSP_LIB_PATHS) {
    lhdcv3_dsp_lib_handle = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
    if (lhdcv3_dsp_lib_handle != nullptr) {
      break;
    }
  }
  if (lhdcv3_dsp_lib_handle == nullptr) {
    log::info("LHDCv3 DSP library unavailable ({})", dlerror());
    return false;
  }

  for (const char* path : LHDCV3_ENC_LIB_PATHS) {
    lhdcv3_enc_lib_handle = dlopen(path, RTLD_NOW);
    if (lhdcv3_enc_lib_handle != nullptr) {
      break;
    }
  }
  if (lhdcv3_enc_lib_handle == nullptr) {
    log::info("LHDCv3 encoder library unavailable ({})", dlerror());
    dlclose(lhdcv3_dsp_lib_handle);
    lhdcv3_dsp_lib_handle = nullptr;
    return false;
  }

  lhdcv3_get_handle_func =
          reinterpret_cast<tLHDCV3_GET_HANDLE>(dlsym(lhdcv3_enc_lib_handle, "lhdcBT_get_handle"));
  lhdcv3_free_handle_func =
          reinterpret_cast<tLHDCV3_FREE_HANDLE>(dlsym(lhdcv3_enc_lib_handle, "lhdcBT_free_handle"));
  lhdcv3_init_encoder_func = reinterpret_cast<tLHDCV3_INIT_ENCODER>(
          dlsym(lhdcv3_enc_lib_handle, "lhdcBT_init_encoder"));
  lhdcv3_get_block_size_func = reinterpret_cast<tLHDCV3_GET_BLOCK_SIZE>(
          dlsym(lhdcv3_enc_lib_handle, "lhdcBT_get_block_Size"));
  lhdcv3_encode_v3_func =
          reinterpret_cast<tLHDCV3_ENCODE_V3>(dlsym(lhdcv3_enc_lib_handle, "lhdcBT_encodeV3"));
  lhdcv3_set_bitrate_func = reinterpret_cast<tLHDCV3_SET_BITRATE>(
          dlsym(lhdcv3_enc_lib_handle, "lhdcBT_set_bitrate"));
  lhdcv3_set_max_bitrate_func = reinterpret_cast<tLHDCV3_SET_MAX_BITRATE>(
          dlsym(lhdcv3_enc_lib_handle, "lhdcBT_set_max_bitrate"));
  lhdcv3_set_min_bitrate_limit_func = reinterpret_cast<tLHDCV3_SET_MIN_BITRATE_LIMIT>(
          dlsym(lhdcv3_enc_lib_handle, "lhdcBT_set_hasMinBitrateLimit"));
  lhdcv3_get_bitrate_func = reinterpret_cast<tLHDCV3_GET_BITRATE>(
          dlsym(lhdcv3_enc_lib_handle, "lhdcBT_get_bitrate"));
  lhdcv3_adjust_bitrate_func = reinterpret_cast<tLHDCV3_ADJUST_BITRATE>(
          dlsym(lhdcv3_enc_lib_handle, "lhdcBT_adjust_bitrate"));

  if (!lhdcv3_get_handle_func || !lhdcv3_free_handle_func || !lhdcv3_init_encoder_func ||
      !lhdcv3_get_block_size_func || !lhdcv3_encode_v3_func || !lhdcv3_set_bitrate_func ||
      !lhdcv3_set_max_bitrate_func) {
    log::error("missing required symbols in liblhdcBT_enc.so");
    A2DP_VendorUnloadEncoderLhdcV3();
    return false;
  }

  return true;
}

void A2DP_VendorUnloadEncoderLhdcV3(void) {
  for (int i = 0; i < kMaxLhdcV3EncoderSlots; i++) {
    if (a2dp_lhdcv3_encoder_slots[i].has_lhdc_handle && a2dp_lhdcv3_encoder_slots[i].lhdc_handle &&
        lhdcv3_free_handle_func != nullptr) {
      lhdcv3_free_handle_func(a2dp_lhdcv3_encoder_slots[i].lhdc_handle);
    }
    memset(&a2dp_lhdcv3_encoder_slots[i], 0, sizeof(a2dp_lhdcv3_encoder_slots[i]));
  }
  a2dp_lhdcv3_active_slot = 0;

  reset_lib_ptrs();
  if (lhdcv3_enc_lib_handle != nullptr) {
    dlclose(lhdcv3_enc_lib_handle);
    lhdcv3_enc_lib_handle = nullptr;
  }
  if (lhdcv3_dsp_lib_handle != nullptr) {
    dlclose(lhdcv3_dsp_lib_handle);
    lhdcv3_dsp_lib_handle = nullptr;
  }
}

static bool quality_mode_wrapper(uint32_t* out, uint32_t in) {
  if (!out) {
    return false;
  }
  switch (in) {
    case A2DP_LHDC_QUALITY_ABR:
      *out = LHDCV3_LIB_QUALITY_AUTO;
      return true;
    case A2DP_LHDC_QUALITY_HIGH1:
    case A2DP_LHDC_QUALITY_HIGH:
      *out = LHDCV3_LIB_QUALITY_HIGH;
      return true;
    case A2DP_LHDC_QUALITY_MID:
      *out = LHDCV3_LIB_QUALITY_MID;
      return true;
    case A2DP_LHDC_QUALITY_LOW:
      *out = LHDCV3_LIB_QUALITY_LOW;
      return true;
    case A2DP_LHDC_QUALITY_LOW4:
      *out = LHDCV3_LIB_QUALITY_LOW4;
      return true;
    case A2DP_LHDC_QUALITY_LOW3:
      *out = LHDCV3_LIB_QUALITY_LOW3;
      return true;
    case A2DP_LHDC_QUALITY_LOW2:
      *out = LHDCV3_LIB_QUALITY_LOW2;
      return true;
    case A2DP_LHDC_QUALITY_LOW1:
      *out = LHDCV3_LIB_QUALITY_LOW1;
      return true;
    case A2DP_LHDC_QUALITY_LOW0:
      *out = LHDCV3_LIB_QUALITY_LOW0;
      return true;
    default:
      return false;
  }
}

void a2dp_vendor_lhdcv3_encoder_init(const tA2DP_ENCODER_INIT_PEER_PARAMS* p_peer_params,
                                     A2dpCodecConfig* a2dp_codec_config,
                                     a2dp_source_read_callback_t read_callback,
                                     a2dp_source_enqueue_callback_t enqueue_callback) {
  if (p_peer_params == nullptr || a2dp_codec_config == nullptr || read_callback == nullptr ||
      enqueue_callback == nullptr) {
    return;
  }
  if (!A2DP_VendorLoadEncoderLhdcV3()) {
    return;
  }
  if (a2dp_lhdc_encoder_cb.has_lhdc_handle && a2dp_lhdc_encoder_cb.lhdc_handle) {
    lhdcv3_free_handle_func(a2dp_lhdc_encoder_cb.lhdc_handle);
  }
  memset(&a2dp_lhdc_encoder_cb, 0, sizeof(a2dp_lhdc_encoder_cb));
  a2dp_lhdc_encoder_cb.read_callback = read_callback;
  a2dp_lhdc_encoder_cb.enqueue_callback = enqueue_callback;
  a2dp_lhdc_encoder_cb.is_peer_edr = p_peer_params->is_peer_edr;
  a2dp_lhdc_encoder_cb.peer_supports_3mbps = p_peer_params->peer_supports_3mbps;
  a2dp_lhdc_encoder_cb.peer_mtu = p_peer_params->peer_mtu;
  a2dp_lhdc_encoder_cb.timestamp = 0;
#if (BTA_AV_CO_CP_SCMS_T == TRUE)
  a2dp_lhdc_encoder_cb.use_SCMS_T = true;
#endif

  bool restart_input = false, restart_output = false, config_updated = false;
  a2dp_vendor_lhdcv3_encoder_update(a2dp_lhdc_encoder_cb.peer_mtu, a2dp_codec_config,
                                    &restart_input, &restart_output, &config_updated);
}

static void a2dp_vendor_lhdcv3_encoder_update(uint16_t peer_mtu, A2dpCodecConfig* a2dp_codec_config,
                                              bool* p_restart_input, bool* p_restart_output,
                                              bool* p_config_updated) {
  tA2DP_LHDCV3_ENCODER_PARAMS* p_encoder_params = &a2dp_lhdc_encoder_cb.lhdc_encoder_params;
  uint8_t codec_info[AVDT_CODEC_SIZE];
  uint32_t mtu_size = 0;
  uint32_t max_mtu_len = 0;
  uint32_t max_bt_q = A2DP_LHDC_QUALITY_HIGH;
  uint32_t q_lib = LHDCV3_LIB_QUALITY_AUTO;

  *p_restart_input = false;
  *p_restart_output = false;
  *p_config_updated = false;

  if (!lhdcv3_get_handle_func || !a2dp_codec_config->copyOutOtaCodecConfig(codec_info)) {
    return;
  }

  btav_a2dp_codec_config_t codec_config = a2dp_codec_config->getCodecConfig();
  uint32_t lib_ver = A2DP_VendorIsV4LhdcV3(codec_info) ? LHDCV3_LIB_VERSION_V4 : LHDCV3_LIB_VERSION_V3;

  if (!a2dp_lhdc_encoder_cb.has_lhdc_handle) {
    a2dp_lhdc_encoder_cb.lhdc_handle = lhdcv3_get_handle_func(lib_ver);
    if (a2dp_lhdc_encoder_cb.lhdc_handle == nullptr) {
      log::error("lhdcBT_get_handle({}) failed", lib_ver);
      goto fail;
    }
    a2dp_lhdc_encoder_cb.has_lhdc_handle = true;
  }

  a2dp_lhdc_encoder_cb.feeding_params.sample_rate =
          A2DP_VendorGetTrackSampleRateLhdcV3(codec_info);
  a2dp_lhdc_encoder_cb.feeding_params.bits_per_sample =
          A2DP_VendorGetTrackBitsPerSampleLhdcV3(codec_info);
  a2dp_lhdc_encoder_cb.feeding_params.channel_count =
          A2DP_VendorGetTrackChannelCountLhdcV3(codec_info);
  if (a2dp_lhdc_encoder_cb.feeding_params.sample_rate < 0 ||
      a2dp_lhdc_encoder_cb.feeding_params.bits_per_sample < 0 ||
      a2dp_lhdc_encoder_cb.feeding_params.channel_count < 0) {
    goto fail;
  }

  p_encoder_params->sample_rate = a2dp_lhdc_encoder_cb.feeding_params.sample_rate;
  p_encoder_params->bits_per_sample = a2dp_lhdc_encoder_cb.feeding_params.bits_per_sample;

  mtu_size = (BT_DEFAULT_BUFFER_SIZE - A2DP_LHDCV3_OFFSET - sizeof(BT_HDR));
  a2dp_lhdc_encoder_cb.TxAaMtuSize = (mtu_size < peer_mtu) ? mtu_size : (uint32_t)peer_mtu;
#if (BTA_AV_CO_CP_SCMS_T == TRUE)
  max_mtu_len = (uint32_t)(a2dp_lhdc_encoder_cb.TxAaMtuSize - A2DP_LHDC_MPL_HDR_LEN - 1);
#else
  max_mtu_len = (uint32_t)(a2dp_lhdc_encoder_cb.TxAaMtuSize - A2DP_LHDC_MPL_HDR_LEN);
#endif
  // lhdcBT_init_encoder enforces 1 <= mtu <= 4095.
  max_mtu_len = std::clamp<uint32_t>(max_mtu_len, 1, 4095);

  if (A2DP_VendorGetMaxBitRateLhdcV3(&max_bt_q, codec_info)) {
    quality_mode_wrapper(&p_encoder_params->max_target_bitrate, max_bt_q);
  } else {
    p_encoder_params->max_target_bitrate = LHDCV3_LIB_QUALITY_HIGH;
  }
  // lhdcBT_set_max_bitrate rejects index 8 (AUTO); keep max in 0..7.
  p_encoder_params->max_target_bitrate =
          std::min<uint32_t>(p_encoder_params->max_target_bitrate, LHDCV3_LIB_QUALITY_HIGH);

  A2DP_VendorHasLLFlagLhdcV3(&p_encoder_params->isLLEnabled, codec_info);
  A2DP_VendorHasMinBitrateLimitLhdcV3(&p_encoder_params->hasMinBitrateLimit, codec_info);

  if ((codec_config.codec_specific_1 & A2DP_LHDC_VENDOR_CMD_MASK) == A2DP_LHDC_QUALITY_MAGIC_NUM) {
    uint32_t q_bt = codec_config.codec_specific_1 & A2DP_LHDC_QUALITY_MASK;
    if (!quality_mode_wrapper(&q_lib, q_bt)) {
      q_lib = LHDCV3_LIB_QUALITY_AUTO;
    }
  } else {
    q_lib = LHDCV3_LIB_QUALITY_AUTO;
  }
  p_encoder_params->quality_mode_index = q_lib;

  if (btif_a2dp_sharing_is_active()) {
    // Sharing splits EDR bandwidth across two sinks: cap at 500 kbps (MID).
    p_encoder_params->max_target_bitrate =
            std::min<uint32_t>(p_encoder_params->max_target_bitrate, LHDCV3_LIB_QUALITY_MID);
    if (p_encoder_params->quality_mode_index != LHDCV3_LIB_QUALITY_AUTO &&
        p_encoder_params->quality_mode_index > LHDCV3_LIB_QUALITY_MID) {
      p_encoder_params->quality_mode_index = LHDCV3_LIB_QUALITY_MID;
    }
  }

  // Verified ABI: dual_channel must be 0 (<2) and need_padding must be 0.
  if (lhdcv3_init_encoder_func(a2dp_lhdc_encoder_cb.lhdc_handle, p_encoder_params->sample_rate,
                               p_encoder_params->bits_per_sample,
                               p_encoder_params->quality_mode_index, 0, 0, max_mtu_len,
                               (uint32_t)a2dp_vendor_lhdcv3_get_encoder_interval_ms()) != 0) {
    log::error("lhdcBT_init_encoder failed");
    goto fail;
  }

  lhdcv3_set_max_bitrate_func(a2dp_lhdc_encoder_cb.lhdc_handle,
                              p_encoder_params->max_target_bitrate);
  if (lhdcv3_set_min_bitrate_limit_func) {
    lhdcv3_set_min_bitrate_limit_func(a2dp_lhdc_encoder_cb.lhdc_handle,
                                      p_encoder_params->hasMinBitrateLimit != 0);
  }
  lhdcv3_set_bitrate_func(a2dp_lhdc_encoder_cb.lhdc_handle, p_encoder_params->quality_mode_index);
  return;

fail:
  if (a2dp_lhdc_encoder_cb.lhdc_handle) {
    a2dp_vendor_lhdcv3_encoder_cleanup();
  }
}

void a2dp_vendor_lhdcv3_encoder_cleanup(void) {
  if (a2dp_lhdc_encoder_cb.has_lhdc_handle && a2dp_lhdc_encoder_cb.lhdc_handle &&
      lhdcv3_free_handle_func != nullptr) {
    lhdcv3_free_handle_func(a2dp_lhdc_encoder_cb.lhdc_handle);
  }
  memset(&a2dp_lhdc_encoder_cb, 0, sizeof(a2dp_lhdc_encoder_cb));
}

void a2dp_vendor_lhdcv3_feeding_reset(void) {
  memset(&a2dp_lhdc_encoder_cb.lhdc_feeding_state, 0,
         sizeof(a2dp_lhdc_encoder_cb.lhdc_feeding_state));

  uint32_t encoder_interval = (uint32_t)a2dp_vendor_lhdcv3_get_encoder_interval_ms();
  a2dp_lhdc_encoder_cb.lhdc_feeding_state.bytes_per_tick =
          (a2dp_lhdc_encoder_cb.feeding_params.sample_rate *
           a2dp_lhdc_encoder_cb.feeding_params.bits_per_sample / 8 *
           a2dp_lhdc_encoder_cb.feeding_params.channel_count * encoder_interval) /
          1000;
  a2dp_lhdc_encoder_cb.buf_seq = 0;
  a2dp_lhdc_encoder_cb.bytes_read = 0;
  a2dp_lhdc_encoder_cb.lhdc_feeding_state.last_frame_us = 0;

  if (a2dp_lhdc_encoder_cb.lhdc_encoder_params.quality_mode_index == LHDCV3_LIB_QUALITY_AUTO &&
      a2dp_lhdc_encoder_cb.has_lhdc_handle && a2dp_lhdc_encoder_cb.lhdc_handle &&
      lhdcv3_set_bitrate_func) {
    lhdcv3_set_bitrate_func(a2dp_lhdc_encoder_cb.lhdc_handle, LHDCV3_LIB_QUALITY_RESET_ABR);
  }
}

void a2dp_vendor_lhdcv3_feeding_flush(void) {
  a2dp_lhdc_encoder_cb.lhdc_feeding_state.counter = 0;
}

uint64_t a2dp_vendor_lhdcv3_get_encoder_interval_ms(void) {
  return a2dp_lhdc_encoder_cb.lhdc_encoder_params.isLLEnabled
                 ? A2DP_LHDCV3_ENCODER_SHORT_INTERVAL_MS
                 : A2DP_LHDCV3_ENCODER_INTERVAL_MS;
}

int a2dp_vendor_lhdcv3_get_effective_frame_size() { return a2dp_lhdc_encoder_cb.TxAaMtuSize; }

static bool a2dp_lhdcv3_read_feeding(uint8_t* read_buffer, uint32_t samples_per_frame,
                                     uint32_t* bytes_read) {
  uint32_t bytes_per_sample = a2dp_lhdc_encoder_cb.feeding_params.channel_count *
                              a2dp_lhdc_encoder_cb.feeding_params.bits_per_sample / 8;
  uint32_t read_size = samples_per_frame * bytes_per_sample;
  if (read_size == 0 || read_size > kMaxLhdcV3SampleFrame * 2 * 4) {
    return false;
  }

  a2dp_lhdc_encoder_cb.stats.media_read_total_expected_reads_count++;
  a2dp_lhdc_encoder_cb.stats.media_read_total_expected_read_bytes += read_size;

  uint32_t nb_byte_read = a2dp_lhdc_encoder_cb.read_callback(read_buffer, read_size);
  a2dp_lhdc_encoder_cb.stats.media_read_total_actual_read_bytes += nb_byte_read;

  if (nb_byte_read < read_size) {
    if (nb_byte_read == 0) {
      return false;
    }
    memset(read_buffer + nb_byte_read, 0, read_size - nb_byte_read);
    nb_byte_read = read_size;
  }
  a2dp_lhdc_encoder_cb.stats.media_read_total_actual_reads_count++;
  *bytes_read = nb_byte_read;
  return true;
}

void a2dp_vendor_lhdcv3_send_frames(uint64_t timestamp_us) {
  if (!a2dp_lhdc_encoder_cb.has_lhdc_handle || !a2dp_lhdc_encoder_cb.lhdc_handle ||
      !lhdcv3_get_block_size_func || !lhdcv3_encode_v3_func) {
    return;
  }

  int32_t samples_per_frame = lhdcv3_get_block_size_func(a2dp_lhdc_encoder_cb.lhdc_handle);
  if (samples_per_frame <= 0 || static_cast<uint32_t>(samples_per_frame) > kMaxLhdcV3SampleFrame) {
    return;
  }

  uint32_t pcm_bytes_per_frame = static_cast<uint32_t>(samples_per_frame) *
                                 a2dp_lhdc_encoder_cb.feeding_params.channel_count *
                                 a2dp_lhdc_encoder_cb.feeding_params.bits_per_sample / 8;
  if (pcm_bytes_per_frame == 0) {
    return;
  }

  uint32_t encoder_interval = (uint32_t)a2dp_vendor_lhdcv3_get_encoder_interval_ms();
  uint32_t us_this_tick = encoder_interval * 1000;
  if (a2dp_lhdc_encoder_cb.lhdc_feeding_state.last_frame_us != 0) {
    us_this_tick = timestamp_us - a2dp_lhdc_encoder_cb.lhdc_feeding_state.last_frame_us;
  }
  a2dp_lhdc_encoder_cb.lhdc_feeding_state.last_frame_us = timestamp_us;
  a2dp_lhdc_encoder_cb.lhdc_feeding_state.counter +=
          a2dp_lhdc_encoder_cb.lhdc_feeding_state.bytes_per_tick * us_this_tick /
          (encoder_interval * 1000);

  uint8_t nb_frame = a2dp_lhdc_encoder_cb.lhdc_feeding_state.counter / pcm_bytes_per_frame;
  a2dp_lhdc_encoder_cb.lhdc_feeding_state.counter -= nb_frame * pcm_bytes_per_frame;
  if (nb_frame == 0) {
    return;
  }

  uint8_t read_buffer[kMaxLhdcV3SampleFrame * 2 * 4];
  while (nb_frame > 0) {
    BT_HDR* p_buf = (BT_HDR*)osi_malloc(BT_DEFAULT_BUFFER_SIZE);
    if (p_buf == nullptr) {
      return;
    }
    p_buf->offset = A2DP_LHDCV3_OFFSET;
    p_buf->len = 0;
    p_buf->layer_specific = 0;

    uint32_t written = 0;
    uint32_t written_frame = 0;
    do {
      uint32_t temp_bytes_read = 0;
      uint32_t out_frames = 0;
      if (a2dp_lhdcv3_read_feeding(read_buffer, (uint32_t)samples_per_frame, &temp_bytes_read)) {
        a2dp_lhdc_encoder_cb.bytes_read += temp_bytes_read;
        uint8_t* packet = (uint8_t*)(p_buf + 1) + p_buf->offset + p_buf->len;
        int32_t lib_ret = lhdcv3_encode_v3_func(a2dp_lhdc_encoder_cb.lhdc_handle, read_buffer,
                                                packet, &written, &out_frames);
        if (lib_ret != 0) {
          a2dp_lhdc_encoder_cb.stats.media_read_total_dropped_packets++;
          osi_free(p_buf);
          return;
        }
        p_buf->len += written;
        nb_frame--;
        written_frame += out_frames;
      } else {
        a2dp_lhdc_encoder_cb.lhdc_feeding_state.counter += nb_frame * pcm_bytes_per_frame;
        nb_frame = 0;
      }
    } while ((written == 0) && nb_frame);

    if (p_buf->len) {
      p_buf->layer_specific = a2dp_lhdc_encoder_cb.buf_seq++;
      p_buf->layer_specific <<= 8;
      p_buf->layer_specific |= (written_frame << A2DP_LHDC_HDR_NUM_SHIFT);

      *((uint32_t*)(p_buf + 1)) = a2dp_lhdc_encoder_cb.timestamp;
      a2dp_lhdc_encoder_cb.timestamp += (written_frame * samples_per_frame);

      uint32_t bytes_read = a2dp_lhdc_encoder_cb.bytes_read;
      a2dp_lhdc_encoder_cb.bytes_read = 0;
      if (!a2dp_lhdc_encoder_cb.enqueue_callback(p_buf, 1, bytes_read)) {
        return;
      }
    } else {
      a2dp_lhdc_encoder_cb.stats.media_read_total_dropped_packets++;
      osi_free(p_buf);
    }
  }
}

void a2dp_vendor_lhdcv3_set_transmit_queue_length(size_t transmit_queue_length) {
  a2dp_lhdc_encoder_cb.TxQueueLength = transmit_queue_length;

  if (a2dp_lhdc_encoder_cb.lhdc_encoder_params.quality_mode_index == LHDCV3_LIB_QUALITY_AUTO &&
      a2dp_lhdc_encoder_cb.has_lhdc_handle && a2dp_lhdc_encoder_cb.lhdc_handle &&
      lhdcv3_adjust_bitrate_func) {
    lhdcv3_adjust_bitrate_func(a2dp_lhdc_encoder_cb.lhdc_handle, transmit_queue_length);
  }
}

void A2dpCodecConfigLhdcV3Source::debug_codec_dump(int fd) {
  A2dpCodecConfig::debug_codec_dump(fd);
  dprintf(fd, "  LHDCV3 active slot / quality mode                       : %d / %u\n",
          a2dp_lhdcv3_active_slot, a2dp_lhdc_encoder_cb.lhdc_encoder_params.quality_mode_index);
  if (a2dp_lhdc_encoder_cb.has_lhdc_handle && a2dp_lhdc_encoder_cb.lhdc_handle &&
      lhdcv3_get_bitrate_func) {
    int32_t br = lhdcv3_get_bitrate_func(a2dp_lhdc_encoder_cb.lhdc_handle);
    if (br > 0) {
      dprintf(fd, "  LHDCV3 transmission bitrate (Kbps)                      : %d\n", br);
    }
  }
  dprintf(fd, "  LHDCV3 saved transmit queue length                      : %zu\n",
          a2dp_lhdc_encoder_cb.TxQueueLength);
}
