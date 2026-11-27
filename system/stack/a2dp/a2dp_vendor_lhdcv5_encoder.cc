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

#include "stack/include/a2dp_vendor_lhdcv5_encoder.h"

#include <bluetooth/log.h>
#include <dlfcn.h>
#include <lhdcv5BT.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>

#include "btif/include/btif_a2dp_sharing.h"
#include "common/time_util.h"
#include "osi/include/allocator.h"
#include "stack/include/a2dp_vendor_lhdcv5.h"

using namespace bluetooth;

// Weak default definition in case stack is compiled in isolated tests without btif
__attribute__((weak)) bool btif_a2dp_sharing_is_active(void) { return false; }

//
// Encoder for LHDCV5 Source Codec (dlopen + 2-slot Audio Sharing)
//

#define A2DP_LHDC_ENCODER_SHORT_INTERVAL_MS 10
#define A2DP_LHDC_ENCODER_INTERVAL_MS 20

#if (BTA_AV_CO_CP_SCMS_T == TRUE)
#define A2DP_LHDC_OFFSET (AVDT_MEDIA_OFFSET + A2DP_LHDC_MPL_HDR_LEN + 1)
#else
#define A2DP_LHDC_OFFSET (AVDT_MEDIA_OFFSET + A2DP_LHDC_MPL_HDR_LEN)
#endif

static constexpr int kMaxLhdcV5EncoderSlots = 2;

static const char* LHDCV5_DSP_LIB_PATHS[] = {
        "/system_ext/lib64/liblhdcv5.so",
        "/system/lib64/liblhdcv5.so",
        "liblhdcv5.so",
};

static const char* LHDCV5_ENC_LIB_PATHS[] = {
        "/system_ext/lib64/liblhdcv5BT_enc.so",
        "/system/lib64/liblhdcv5BT_enc.so",
        "liblhdcv5BT_enc.so",
};

typedef int32_t (*tLHDCV5_GET_HANDLE)(uint32_t version, HANDLE_LHDC_BT* handle);
typedef int32_t (*tLHDCV5_FREE_HANDLE)(HANDLE_LHDC_BT handle);
typedef int32_t (*tLHDCV5_INIT_ENCODER)(HANDLE_LHDC_BT handle, uint32_t sampling_freq,
                                        uint32_t bits_per_sample, uint32_t bitrate_inx,
                                        uint32_t mtu, uint32_t interval, uint32_t reserved);
typedef int32_t (*tLHDCV5_GET_BLOCK_SIZE)(HANDLE_LHDC_BT handle, uint32_t* samples_per_frame);
typedef int32_t (*tLHDCV5_ENCODE)(HANDLE_LHDC_BT handle, void* p_in_pcm, uint32_t pcm_bytes,
                                  uint8_t* p_out_buf, uint32_t out_buf_bytes, uint32_t* p_out_bytes,
                                  uint32_t* p_out_frames);
typedef int32_t (*tLHDCV5_SET_BITRATE)(HANDLE_LHDC_BT handle, uint32_t bitrate_inx);
typedef int32_t (*tLHDCV5_SET_MAX_BITRATE)(HANDLE_LHDC_BT handle, uint32_t max_bitrate_inx);
typedef int32_t (*tLHDCV5_SET_MIN_BITRATE)(HANDLE_LHDC_BT handle, uint32_t min_bitrate_inx);
typedef int32_t (*tLHDCV5_GET_BITRATE)(HANDLE_LHDC_BT handle, uint32_t* bitrate);
typedef int32_t (*tLHDCV5_ADJUST_BITRATE)(HANDLE_LHDC_BT handle, uint32_t queueLen);

static void* lhdcv5_dsp_lib_handle = nullptr;
static void* lhdcv5_enc_lib_handle = nullptr;

static tLHDCV5_GET_HANDLE lhdcv5_get_handle_func = nullptr;
static tLHDCV5_FREE_HANDLE lhdcv5_free_handle_func = nullptr;
static tLHDCV5_INIT_ENCODER lhdcv5_init_encoder_func = nullptr;
static tLHDCV5_GET_BLOCK_SIZE lhdcv5_get_block_size_func = nullptr;
static tLHDCV5_ENCODE lhdcv5_encode_func = nullptr;
static tLHDCV5_SET_BITRATE lhdcv5_set_bitrate_func = nullptr;
static tLHDCV5_SET_MAX_BITRATE lhdcv5_set_max_bitrate_func = nullptr;
static tLHDCV5_SET_MIN_BITRATE lhdcv5_set_min_bitrate_func = nullptr;
static tLHDCV5_GET_BITRATE lhdcv5_get_bitrate_func = nullptr;
static tLHDCV5_ADJUST_BITRATE lhdcv5_adjust_bitrate_func = nullptr;

typedef struct {
  tA2DP_SAMPLE_RATE sample_rate;
  uint32_t bits_per_sample;
  uint32_t quality_mode_index;
  uint32_t pcm_fmt;
  uint32_t max_target_bitrate;
  uint32_t min_target_bitrate;
  uint8_t isLLEnabled;
  uint8_t isLLessEnabled;
} tA2DP_LHDCV5_ENCODER_PARAMS;

typedef struct {
  uint32_t counter;
  uint32_t bytes_per_tick; /* pcm bytes read each media task tick */
  uint64_t last_frame_us;
} tA2DP_LHDCV5_FEEDING_STATE;

typedef struct {
  uint64_t session_start_us;

  uint32_t media_read_total_expected_packets;
  uint32_t media_read_total_expected_reads_count;
  uint32_t media_read_total_expected_read_bytes;

  uint32_t media_read_total_dropped_packets;
  uint32_t media_read_total_actual_reads_count;
  uint32_t media_read_total_actual_read_bytes;
} a2dp_lhdcv5_encoder_stats_t;

typedef struct {
  a2dp_source_read_callback_t read_callback;
  a2dp_source_enqueue_callback_t enqueue_callback;
  uint32_t TxAaMtuSize;
  uint32_t TxQueueLength;

  bool use_SCMS_T;
  bool is_peer_edr;          // True if the peer device supports EDR
  bool peer_supports_3mbps;  // True if the peer device supports 3Mbps EDR
  uint16_t peer_mtu;         // MTU of the A2DP peer
  uint32_t timestamp;        // Timestamp for the A2DP frames

  HANDLE_LHDC_BT lhdc_handle;
  bool has_lhdc_handle;  // True if lhdc_handle is valid

  tA2DP_FEEDING_PARAMS feeding_params;
  tA2DP_LHDCV5_ENCODER_PARAMS lhdc_encoder_params;
  tA2DP_LHDCV5_FEEDING_STATE lhdc_feeding_state;

  a2dp_lhdcv5_encoder_stats_t stats;
  uint32_t buf_seq;
  uint32_t bytes_read;
} tA2DP_LHDCV5_ENCODER_CB;

// Dual-A2DP Audio Sharing maintains two independent encoder states (slot 0 and slot 1)
static tA2DP_LHDCV5_ENCODER_CB a2dp_lhdc_encoder_slots[kMaxLhdcV5EncoderSlots];
static int a2dp_lhdc_active_slot = 0;
#define a2dp_lhdc_encoder_cb (a2dp_lhdc_encoder_slots[a2dp_lhdc_active_slot])

static void a2dp_vendor_lhdcv5_encoder_update(uint16_t peer_mtu, A2dpCodecConfig* a2dp_codec_config,
                                              bool* p_restart_input, bool* p_restart_output,
                                              bool* p_config_updated);

static void a2dp_lhdcv5_get_num_frame_iteration(uint8_t* num_of_iterations, uint8_t* num_of_frames,
                                                uint64_t timestamp_us);

static void a2dp_lhdcV5_encode_frames(uint8_t nb_frame);

static bool a2dp_lhdcv5_read_feeding(uint8_t* read_buffer, uint32_t* bytes_read);

static std::string quality_mode_index_to_name(uint32_t quality_mode_index);

static void* load_func(void* handle, const char* name) {
  void* func = dlsym(handle, name);
  if (func == nullptr) {
    log::error("cannot find symbol {} in library: {}", name, dlerror());
  }
  return func;
}

static void reset_lib_ptrs() {
  lhdcv5_get_handle_func = nullptr;
  lhdcv5_free_handle_func = nullptr;
  lhdcv5_init_encoder_func = nullptr;
  lhdcv5_get_block_size_func = nullptr;
  lhdcv5_encode_func = nullptr;
  lhdcv5_set_bitrate_func = nullptr;
  lhdcv5_set_max_bitrate_func = nullptr;
  lhdcv5_set_min_bitrate_func = nullptr;
  lhdcv5_get_bitrate_func = nullptr;
  lhdcv5_adjust_bitrate_func = nullptr;
}

void a2dp_vendor_lhdcv5_encoder_select_slot(int slot) {
  if (slot < 0 || slot >= kMaxLhdcV5EncoderSlots) {
    log::warn("invalid LHDCv5 encoder slot {}, ignoring", slot);
    return;
  }
  a2dp_lhdc_active_slot = slot;
}

bool A2DP_VendorLoadEncoderLhdcV5(void) {
  if (lhdcv5_enc_lib_handle != nullptr) {
    return true;
  }

  memset(a2dp_lhdc_encoder_slots, 0, sizeof(a2dp_lhdc_encoder_slots));
  a2dp_lhdc_active_slot = 0;

  // Load dependency liblhdcv5.so globally first so DT_NEEDED symbols resolve cleanly.
  for (const char* path : LHDCV5_DSP_LIB_PATHS) {
    lhdcv5_dsp_lib_handle = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
    if (lhdcv5_dsp_lib_handle != nullptr) {
      break;
    }
  }
  if (lhdcv5_dsp_lib_handle == nullptr) {
    log::info("LHDCv5 encoder DSP library unavailable ({})", dlerror());
    return false;
  }

  for (const char* path : LHDCV5_ENC_LIB_PATHS) {
    lhdcv5_enc_lib_handle = dlopen(path, RTLD_NOW);
    if (lhdcv5_enc_lib_handle != nullptr) {
      break;
    }
  }
  if (lhdcv5_enc_lib_handle == nullptr) {
    log::info("LHDCv5 encoder library unavailable ({})", dlerror());
    dlclose(lhdcv5_dsp_lib_handle);
    lhdcv5_dsp_lib_handle = nullptr;
    return false;
  }

  lhdcv5_get_handle_func =
          reinterpret_cast<tLHDCV5_GET_HANDLE>(load_func(lhdcv5_enc_lib_handle, "lhdcv5BT_get_handle"));
  lhdcv5_free_handle_func = reinterpret_cast<tLHDCV5_FREE_HANDLE>(
          load_func(lhdcv5_enc_lib_handle, "lhdcv5BT_free_handle"));
  lhdcv5_init_encoder_func = reinterpret_cast<tLHDCV5_INIT_ENCODER>(
          load_func(lhdcv5_enc_lib_handle, "lhdcv5BT_init_encoder"));
  lhdcv5_get_block_size_func = reinterpret_cast<tLHDCV5_GET_BLOCK_SIZE>(
          load_func(lhdcv5_enc_lib_handle, "lhdcv5BT_get_block_Size"));
  lhdcv5_encode_func =
          reinterpret_cast<tLHDCV5_ENCODE>(load_func(lhdcv5_enc_lib_handle, "lhdcv5BT_encode"));
  lhdcv5_set_bitrate_func = reinterpret_cast<tLHDCV5_SET_BITRATE>(
          load_func(lhdcv5_enc_lib_handle, "lhdcv5BT_set_bitrate"));
  lhdcv5_set_max_bitrate_func = reinterpret_cast<tLHDCV5_SET_MAX_BITRATE>(
          load_func(lhdcv5_enc_lib_handle, "lhdcv5BT_set_max_bitrate"));
  lhdcv5_set_min_bitrate_func = reinterpret_cast<tLHDCV5_SET_MIN_BITRATE>(
          load_func(lhdcv5_enc_lib_handle, "lhdcv5BT_set_min_bitrate"));
  lhdcv5_get_bitrate_func = reinterpret_cast<tLHDCV5_GET_BITRATE>(
          load_func(lhdcv5_enc_lib_handle, "lhdcv5BT_get_bitrate"));
  lhdcv5_adjust_bitrate_func = reinterpret_cast<tLHDCV5_ADJUST_BITRATE>(
          dlsym(lhdcv5_enc_lib_handle, "lhdcv5BT_adjust_bitrate"));

  if (!lhdcv5_get_handle_func || !lhdcv5_free_handle_func || !lhdcv5_init_encoder_func ||
      !lhdcv5_get_block_size_func || !lhdcv5_encode_func || !lhdcv5_set_bitrate_func ||
      !lhdcv5_set_max_bitrate_func || !lhdcv5_set_min_bitrate_func || !lhdcv5_get_bitrate_func) {
    A2DP_VendorUnloadEncoderLhdcV5();
    return false;
  }

  return true;
}

void A2DP_VendorUnloadEncoderLhdcV5(void) {
  for (int i = 0; i < kMaxLhdcV5EncoderSlots; i++) {
    if (a2dp_lhdc_encoder_slots[i].has_lhdc_handle && a2dp_lhdc_encoder_slots[i].lhdc_handle &&
        lhdcv5_free_handle_func != nullptr) {
      int32_t ret = lhdcv5_free_handle_func(a2dp_lhdc_encoder_slots[i].lhdc_handle);
      if (ret < 0) {
        log::error("slot {} free handle error {}", i, ret);
      }
    }
    memset(&a2dp_lhdc_encoder_slots[i], 0, sizeof(a2dp_lhdc_encoder_slots[i]));
  }
  a2dp_lhdc_active_slot = 0;

  reset_lib_ptrs();
  if (lhdcv5_enc_lib_handle != nullptr) {
    dlclose(lhdcv5_enc_lib_handle);
    lhdcv5_enc_lib_handle = nullptr;
  }
  if (lhdcv5_dsp_lib_handle != nullptr) {
    dlclose(lhdcv5_dsp_lib_handle);
    lhdcv5_dsp_lib_handle = nullptr;
  }
}

void a2dp_vendor_lhdcv5_encoder_init(const tA2DP_ENCODER_INIT_PEER_PARAMS* p_peer_params,
                                     A2dpCodecConfig* a2dp_codec_config,
                                     a2dp_source_read_callback_t read_callback,
                                     a2dp_source_enqueue_callback_t enqueue_callback) {
  if (p_peer_params == nullptr || a2dp_codec_config == nullptr || read_callback == nullptr ||
      enqueue_callback == nullptr) {
    log::error("null input");
    return;
  }

  if (!A2DP_VendorLoadEncoderLhdcV5()) {
    log::error("cannot load LHDCv5 encoder");
    return;
  }

  if (a2dp_lhdc_encoder_cb.has_lhdc_handle && a2dp_lhdc_encoder_cb.lhdc_handle) {
    int32_t ret = lhdcv5_free_handle_func(a2dp_lhdc_encoder_cb.lhdc_handle);
    if (ret < 0) {
      log::error("free handle error {}", ret);
      return;
    }
  }

  memset(&a2dp_lhdc_encoder_cb, 0, sizeof(a2dp_lhdc_encoder_cb));

  a2dp_lhdc_encoder_cb.stats.session_start_us = bluetooth::common::time_get_os_boottime_us();

  a2dp_lhdc_encoder_cb.read_callback = read_callback;
  a2dp_lhdc_encoder_cb.enqueue_callback = enqueue_callback;
  a2dp_lhdc_encoder_cb.is_peer_edr = p_peer_params->is_peer_edr;
  a2dp_lhdc_encoder_cb.peer_supports_3mbps = p_peer_params->peer_supports_3mbps;
  a2dp_lhdc_encoder_cb.peer_mtu = p_peer_params->peer_mtu;
  a2dp_lhdc_encoder_cb.timestamp = 0;

  a2dp_lhdc_encoder_cb.use_SCMS_T = false;
#if (BTA_AV_CO_CP_SCMS_T == TRUE)
  a2dp_lhdc_encoder_cb.use_SCMS_T = true;
#endif

  bool restart_input = false;
  bool restart_output = false;
  bool config_updated = false;
  a2dp_vendor_lhdcv5_encoder_update(a2dp_lhdc_encoder_cb.peer_mtu, a2dp_codec_config,
                                    &restart_input, &restart_output, &config_updated);
}

static bool a2dp_vendor_lhdcv5_qualitymode_wrapper(uint32_t* out, uint32_t in) {
  if (!out) {
    return false;
  }

  switch (in) {
    case A2DP_LHDC_QUALITY_ABR:
      *out = LHDC_QUALITY_AUTO;
      return true;
    case A2DP_LHDC_QUALITY_HIGH1:
      *out = LHDC_QUALITY_HIGH1;
      return true;
    case A2DP_LHDC_QUALITY_HIGH:
      *out = LHDC_QUALITY_HIGH;
      return true;
    case A2DP_LHDC_QUALITY_MID:
      *out = LHDC_QUALITY_MID;
      return true;
    case A2DP_LHDC_QUALITY_LOW:
      *out = LHDC_QUALITY_LOW;
      return true;
    case A2DP_LHDC_QUALITY_LOW4:
      *out = LHDC_QUALITY_LOW4;
      return true;
    case A2DP_LHDC_QUALITY_LOW3:
      *out = LHDC_QUALITY_LOW3;
      return true;
    case A2DP_LHDC_QUALITY_LOW2:
      *out = LHDC_QUALITY_LOW2;
      return true;
    case A2DP_LHDC_QUALITY_LOW1:
      *out = LHDC_QUALITY_LOW1;
      return true;
    case A2DP_LHDC_QUALITY_LOW0:
      *out = LHDC_QUALITY_LOW0;
      return true;
  }

  return false;
}

static void a2dp_vendor_lhdcv5_encoder_update(uint16_t peer_mtu, A2dpCodecConfig* a2dp_codec_config,
                                              bool* p_restart_input, bool* p_restart_output,
                                              bool* p_config_updated) {
  tA2DP_LHDCV5_ENCODER_PARAMS* p_encoder_params = &a2dp_lhdc_encoder_cb.lhdc_encoder_params;
  uint8_t codec_info[AVDT_CODEC_SIZE];
  uint32_t verCode = 0;
  int32_t lib_ret = 0;
  uint32_t mtu_size = 0;
  uint32_t max_mtu_len = 0;
  uint32_t newValue_bt = 0, newValue_lib = 0;
  tA2DP_FEEDING_PARAMS* p_feeding_params;
  const uint8_t* p_codec_info;
  btav_a2dp_codec_config_t codec_config;

  *p_restart_input = false;
  *p_restart_output = false;
  *p_config_updated = false;

  if (!lhdcv5_get_handle_func) {
    log::error("LHDCv5 encoder library not loaded");
    return;
  }

  if (!a2dp_codec_config->copyOutOtaCodecConfig(codec_info)) {
    log::error("Cannot update the codec encoder for {}: invalid codec config",
               a2dp_codec_config->name());
    return;
  }
  p_codec_info = codec_info;
  codec_config = a2dp_codec_config->getCodecConfig();

  if (!A2DP_VendorGetVersionLhdcV5(&verCode, p_codec_info)) {
    log::error("get version error!");
    goto fail;
  }

  if (!a2dp_lhdc_encoder_cb.has_lhdc_handle) {
    a2dp_lhdc_encoder_cb.lhdc_handle = nullptr;
    lib_ret = lhdcv5_get_handle_func(verCode, &a2dp_lhdc_encoder_cb.lhdc_handle);
    if (lib_ret != LHDC_FRET_SUCCESS || a2dp_lhdc_encoder_cb.lhdc_handle == nullptr) {
      log::error("[lib_ret] lhdc_get_handle error {}", lib_ret);
      goto fail;
    }
    a2dp_lhdc_encoder_cb.has_lhdc_handle = true;
  }

  p_feeding_params = &a2dp_lhdc_encoder_cb.feeding_params;
  p_feeding_params->sample_rate = A2DP_VendorGetTrackSampleRateLhdcV5(p_codec_info);
  if (p_feeding_params->sample_rate < 0) {
    log::error("get track sample rate error");
    goto fail;
  }

  p_feeding_params->bits_per_sample = A2DP_VendorGetTrackBitsPerSampleLhdcV5(p_codec_info);
  if (p_feeding_params->bits_per_sample < 0) {
    log::error("get bit per sample error");
    goto fail;
  }

  p_feeding_params->channel_count = A2DP_VendorGetTrackChannelCountLhdcV5(p_codec_info);
  if (p_feeding_params->channel_count < 0) {
    log::error("get channel count error");
    goto fail;
  }

  p_encoder_params->sample_rate = a2dp_lhdc_encoder_cb.feeding_params.sample_rate;

  mtu_size = (BT_DEFAULT_BUFFER_SIZE - A2DP_LHDC_OFFSET - sizeof(BT_HDR));
  a2dp_lhdc_encoder_cb.TxAaMtuSize = (mtu_size < peer_mtu) ? mtu_size : (uint32_t)peer_mtu;
#if (BTA_AV_CO_CP_SCMS_T == TRUE)
  max_mtu_len = (uint32_t)(a2dp_lhdc_encoder_cb.TxAaMtuSize - A2DP_LHDC_MPL_HDR_LEN - 1);
#else
  max_mtu_len = (uint32_t)(a2dp_lhdc_encoder_cb.TxAaMtuSize - A2DP_LHDC_MPL_HDR_LEN);
#endif

  if (!A2DP_VendorGetMaxBitRateLhdcV5(&newValue_bt, p_codec_info)) {
    log::error("get max_target_bitrate error");
    goto fail;
  }
  if (!a2dp_vendor_lhdcv5_qualitymode_wrapper(&newValue_lib, newValue_bt)) {
    log::error("wrap MBR quality mode error");
    goto fail;
  }
  p_encoder_params->max_target_bitrate = newValue_lib;

  if (!A2DP_VendorGetMinBitRateLhdcV5(&newValue_bt, p_codec_info)) {
    log::error("get min_target_bitrate error");
    goto fail;
  }
  if (!a2dp_vendor_lhdcv5_qualitymode_wrapper(&newValue_lib, newValue_bt)) {
    log::error("wrap mBR quality mode error");
    goto fail;
  }
  p_encoder_params->min_target_bitrate = newValue_lib;

  if (!A2DP_VendorHasLLFlagLhdcV5(&(p_encoder_params->isLLEnabled), p_codec_info)) {
    log::error("get Low latency enable error");
    goto fail;
  }

  switch ((int)p_feeding_params->bits_per_sample) {
    case 16:
      p_encoder_params->pcm_fmt = LHDCBT_SMPL_FMT_S16;
      break;
    case 24:
      p_encoder_params->pcm_fmt = LHDCBT_SMPL_FMT_S24;
      break;
  }

  if ((codec_config.codec_specific_1 & A2DP_LHDC_VENDOR_CMD_MASK) == A2DP_LHDC_QUALITY_MAGIC_NUM) {
    newValue_bt = (codec_config.codec_specific_1 & A2DP_LHDC_QUALITY_MASK);
    if (!a2dp_vendor_lhdcv5_qualitymode_wrapper(&newValue_lib, newValue_bt)) {
      log::error("wrap quality mode error");
      goto fail;
    }
    p_encoder_params->quality_mode_index = newValue_lib;
  } else {
    newValue_bt = A2DP_LHDC_QUALITY_ABR;
    if (!a2dp_vendor_lhdcv5_qualitymode_wrapper(&newValue_lib, newValue_bt)) {
      log::error("(default) wrap quality mode error");
      goto fail;
    }
    p_encoder_params->quality_mode_index = newValue_lib;
  }

  if (btif_a2dp_sharing_is_active()) {
    // Sharing shares EDR bandwidth between two sinks: cap at 500 kbps (MID).
    // liblhdcv5BT_enc.so rejects set_max_bitrate values below LHDC_QUALITY_LOW (5).
    p_encoder_params->max_target_bitrate =
            std::min<uint32_t>(p_encoder_params->max_target_bitrate, LHDC_QUALITY_MID);
    p_encoder_params->min_target_bitrate =
            std::min<uint32_t>(p_encoder_params->min_target_bitrate, p_encoder_params->max_target_bitrate);
    if (p_encoder_params->quality_mode_index != LHDC_QUALITY_AUTO &&
        p_encoder_params->quality_mode_index > LHDC_QUALITY_MID) {
      p_encoder_params->quality_mode_index = LHDC_QUALITY_MID;
    }
  }

  lib_ret = lhdcv5_init_encoder_func(
          a2dp_lhdc_encoder_cb.lhdc_handle, p_encoder_params->sample_rate,
          p_encoder_params->pcm_fmt, p_encoder_params->quality_mode_index, max_mtu_len,
          (uint32_t)a2dp_vendor_lhdcv5_get_encoder_interval_ms(), 0);
  if (lib_ret != LHDC_FRET_SUCCESS) {
    log::error("[lib_ret] lhdc_init_encoder {}", lib_ret);
    goto fail;
  }

  lib_ret = lhdcv5_set_max_bitrate_func(a2dp_lhdc_encoder_cb.lhdc_handle,
                                        p_encoder_params->max_target_bitrate);
  if (lib_ret != LHDC_FRET_SUCCESS) {
    log::error("[lib_ret] set_max_bitrate {}", lib_ret);
    goto fail;
  }

  lib_ret = lhdcv5_set_min_bitrate_func(a2dp_lhdc_encoder_cb.lhdc_handle,
                                        p_encoder_params->min_target_bitrate);
  if (lib_ret != LHDC_FRET_SUCCESS) {
    log::error("[lib_ret] set_min_bitrate {}", lib_ret);
    goto fail;
  }

  lib_ret = lhdcv5_set_bitrate_func(a2dp_lhdc_encoder_cb.lhdc_handle,
                                    p_encoder_params->quality_mode_index);
  if (lib_ret != LHDC_FRET_SUCCESS) {
    log::error("[lib_ret] set_bitrate {}", lib_ret);
    goto fail;
  }

  return;

fail:
  if (a2dp_lhdc_encoder_cb.lhdc_handle) {
    a2dp_vendor_lhdcv5_encoder_cleanup();
  }
}

void a2dp_vendor_lhdcv5_encoder_cleanup(void) {
  if (a2dp_lhdc_encoder_cb.has_lhdc_handle && a2dp_lhdc_encoder_cb.lhdc_handle &&
      lhdcv5_free_handle_func != nullptr) {
    int32_t lib_ret = lhdcv5_free_handle_func(a2dp_lhdc_encoder_cb.lhdc_handle);
    if (lib_ret != LHDC_FRET_SUCCESS) {
      log::error("free handle error {}", lib_ret);
      return;
    }
  } else {
    log::debug("nothing to clean in slot {}", a2dp_lhdc_active_slot);
    return;
  }
  memset(&a2dp_lhdc_encoder_cb, 0, sizeof(a2dp_lhdc_encoder_cb));
  log::debug("slot {} encoder cleaned up", a2dp_lhdc_active_slot);
}

void a2dp_vendor_lhdcv5_feeding_reset(void) {
  memset(&a2dp_lhdc_encoder_cb.lhdc_feeding_state, 0,
         sizeof(a2dp_lhdc_encoder_cb.lhdc_feeding_state));

  uint32_t encoder_interval = (uint32_t)a2dp_vendor_lhdcv5_get_encoder_interval_ms();
  a2dp_lhdc_encoder_cb.lhdc_feeding_state.bytes_per_tick =
          (a2dp_lhdc_encoder_cb.feeding_params.sample_rate *
           a2dp_lhdc_encoder_cb.feeding_params.bits_per_sample / 8 *
           a2dp_lhdc_encoder_cb.feeding_params.channel_count * encoder_interval) /
          1000;
  a2dp_lhdc_encoder_cb.buf_seq = 0;
  a2dp_lhdc_encoder_cb.bytes_read = 0;
  a2dp_lhdc_encoder_cb.lhdc_feeding_state.last_frame_us = 0;

  tA2DP_LHDCV5_ENCODER_PARAMS* p_encoder_params = &a2dp_lhdc_encoder_cb.lhdc_encoder_params;
  if (p_encoder_params->quality_mode_index == LHDC_QUALITY_AUTO &&
      a2dp_lhdc_encoder_cb.has_lhdc_handle && a2dp_lhdc_encoder_cb.lhdc_handle &&
      lhdcv5_set_bitrate_func) {
    lhdcv5_set_bitrate_func(a2dp_lhdc_encoder_cb.lhdc_handle, LHDC_QUALITY_CTRL_RESET_ABR);
  }
}

void a2dp_vendor_lhdcv5_feeding_flush(void) {
  a2dp_lhdc_encoder_cb.lhdc_feeding_state.counter = 0;
}

uint64_t a2dp_vendor_lhdcv5_get_encoder_interval_ms(void) {
  return a2dp_lhdc_encoder_cb.lhdc_encoder_params.isLLEnabled ? A2DP_LHDC_ENCODER_SHORT_INTERVAL_MS
                                                              : A2DP_LHDC_ENCODER_INTERVAL_MS;
}

int a2dp_vendor_lhdcv5_get_effective_frame_size() { return a2dp_lhdc_encoder_cb.TxAaMtuSize; }

void a2dp_vendor_lhdcv5_send_frames(uint64_t timestamp_us) {
  uint8_t nb_frame = 0;
  uint8_t nb_iterations = 0;

  a2dp_lhdcv5_get_num_frame_iteration(&nb_iterations, &nb_frame, timestamp_us);
  if (nb_frame == 0) {
    return;
  }

  for (uint8_t counter = 0; counter < nb_iterations; counter++) {
    a2dp_lhdcV5_encode_frames(nb_frame);
  }
}

static void a2dp_lhdcv5_get_num_frame_iteration(uint8_t* num_of_iterations, uint8_t* num_of_frames,
                                                uint64_t timestamp_us) {
  uint32_t result = 0;
  uint8_t nof = 0;
  uint8_t noi = 1;
  uint32_t pcm_bytes_per_frame = 0;
  uint32_t samples_per_frame = 0;
  int32_t lib_ret = 0;

  if (!a2dp_lhdc_encoder_cb.has_lhdc_handle || !lhdcv5_get_block_size_func) {
    return;
  }

  lib_ret = lhdcv5_get_block_size_func(a2dp_lhdc_encoder_cb.lhdc_handle, &samples_per_frame);
  if (lib_ret != LHDC_FRET_SUCCESS) {
    log::debug("get block size error {}", lib_ret);
    return;
  }

  pcm_bytes_per_frame = samples_per_frame * a2dp_lhdc_encoder_cb.feeding_params.channel_count *
                        a2dp_lhdc_encoder_cb.feeding_params.bits_per_sample / 8;
  if (pcm_bytes_per_frame == 0) {
    return;
  }

  uint32_t encoder_interval = (uint32_t)a2dp_vendor_lhdcv5_get_encoder_interval_ms();
  uint32_t us_this_tick = encoder_interval * 1000;
  uint64_t now_us = timestamp_us;

  if (a2dp_lhdc_encoder_cb.lhdc_feeding_state.last_frame_us != 0) {
    us_this_tick = (now_us - a2dp_lhdc_encoder_cb.lhdc_feeding_state.last_frame_us);
  }
  a2dp_lhdc_encoder_cb.lhdc_feeding_state.last_frame_us = now_us;

  a2dp_lhdc_encoder_cb.lhdc_feeding_state.counter +=
          a2dp_lhdc_encoder_cb.lhdc_feeding_state.bytes_per_tick * us_this_tick /
          (encoder_interval * 1000);

  result = a2dp_lhdc_encoder_cb.lhdc_feeding_state.counter / pcm_bytes_per_frame;
  a2dp_lhdc_encoder_cb.lhdc_feeding_state.counter -= result * pcm_bytes_per_frame;
  nof = result;

  *num_of_frames = nof;
  *num_of_iterations = noi;
}

static BT_HDR* bt_buf_new(void) {
  BT_HDR* p_buf = (BT_HDR*)osi_malloc(BT_DEFAULT_BUFFER_SIZE);
  if (p_buf == nullptr) {
    log::error("bt_buf_new failed!");
    return nullptr;
  }

  p_buf->offset = A2DP_LHDC_OFFSET;
  p_buf->len = 0;
  p_buf->layer_specific = 0;
  return p_buf;
}

static void a2dp_lhdcV5_encode_frames(uint8_t nb_frame) {
  uint8_t read_buffer[LHDC_MAX_SAMPLE_FRAME * 2 * 4];
  uint32_t samples_per_frame = 0;
  uint32_t out_frames = 0;
  uint32_t written = 0;
  uint32_t bytes_read = 0;
  uint8_t* packet = nullptr;
  BT_HDR* p_buf = nullptr;
  int32_t lib_ret = 0;
  uint32_t pcm_bytes_per_frame = 0;
  uint32_t written_frame = 0;
  uint32_t temp_bytes_read = 0;

  if (!a2dp_lhdc_encoder_cb.has_lhdc_handle || !a2dp_lhdc_encoder_cb.lhdc_handle ||
      !lhdcv5_get_block_size_func || !lhdcv5_encode_func) {
    log::error("encoder handle invalid error");
    return;
  }

  lib_ret = lhdcv5_get_block_size_func(a2dp_lhdc_encoder_cb.lhdc_handle, &samples_per_frame);
  if (lib_ret != LHDC_FRET_SUCCESS) {
    log::error("[lib_ret] lhdc_get_block_size error {}", lib_ret);
    return;
  }
  pcm_bytes_per_frame = samples_per_frame * a2dp_lhdc_encoder_cb.feeding_params.channel_count *
                        a2dp_lhdc_encoder_cb.feeding_params.bits_per_sample / 8;

  if (pcm_bytes_per_frame > sizeof(read_buffer)) {
    log::error("expected read size error");
    return;
  }

  while (nb_frame) {
    if ((p_buf = bt_buf_new()) == nullptr) {
      log::error("create buf error");
      return;
    }

    written_frame = 0;
    do {
      temp_bytes_read = 0;
      if (a2dp_lhdcv5_read_feeding(read_buffer, &temp_bytes_read)) {
        a2dp_lhdc_encoder_cb.bytes_read += temp_bytes_read;
        packet = (uint8_t*)(p_buf + 1) + p_buf->offset + p_buf->len;

        lib_ret = lhdcv5_encode_func(
                a2dp_lhdc_encoder_cb.lhdc_handle, read_buffer, temp_bytes_read, packet,
                BT_DEFAULT_BUFFER_SIZE - (p_buf->offset + p_buf->len + sizeof(BT_HDR)), &written,
                &out_frames);

        if (lib_ret != LHDC_FRET_SUCCESS) {
          log::error("[lib_ret] lhdc_encode_func error {}", lib_ret);
          a2dp_lhdc_encoder_cb.stats.media_read_total_dropped_packets++;
          osi_free(p_buf);
          return;
        }

        p_buf->len += written;
        nb_frame--;
        written_frame += out_frames;
      } else {
        a2dp_lhdc_encoder_cb.lhdc_feeding_state.counter +=
                nb_frame * samples_per_frame * a2dp_lhdc_encoder_cb.feeding_params.channel_count *
                a2dp_lhdc_encoder_cb.feeding_params.bits_per_sample / 8;
        nb_frame = 0;
      }
    } while ((written == 0) && nb_frame);

    if (p_buf->len) {
      p_buf->layer_specific = a2dp_lhdc_encoder_cb.buf_seq++;
      p_buf->layer_specific <<= 8;
      p_buf->layer_specific |= (written_frame << A2DP_LHDC_HDR_NUM_SHIFT);

      *((uint32_t*)(p_buf + 1)) = a2dp_lhdc_encoder_cb.timestamp;
      a2dp_lhdc_encoder_cb.timestamp += (written_frame * samples_per_frame);

      bytes_read = a2dp_lhdc_encoder_cb.bytes_read;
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

static bool a2dp_lhdcv5_read_feeding(uint8_t* read_buffer, uint32_t* bytes_read) {
  uint32_t read_size = 0;
  uint32_t samples_per_frame = 0;
  uint32_t bytes_per_sample = a2dp_lhdc_encoder_cb.feeding_params.channel_count *
                              a2dp_lhdc_encoder_cb.feeding_params.bits_per_sample / 8;
  uint32_t nb_byte_read;

  if (read_buffer == nullptr || bytes_read == nullptr || !lhdcv5_get_block_size_func) {
    return false;
  }

  int32_t lib_ret = lhdcv5_get_block_size_func(a2dp_lhdc_encoder_cb.lhdc_handle, &samples_per_frame);
  if (lib_ret != LHDC_FRET_SUCCESS) {
    return false;
  }
  read_size = samples_per_frame * bytes_per_sample;

  a2dp_lhdc_encoder_cb.stats.media_read_total_expected_reads_count++;
  a2dp_lhdc_encoder_cb.stats.media_read_total_expected_read_bytes += read_size;

  nb_byte_read = a2dp_lhdc_encoder_cb.read_callback(read_buffer, read_size);
  a2dp_lhdc_encoder_cb.stats.media_read_total_actual_read_bytes += nb_byte_read;

  if (nb_byte_read < read_size) {
    if (nb_byte_read == 0) {
      return false;
    }
    memset(((uint8_t*)read_buffer) + nb_byte_read, 0, read_size - nb_byte_read);
    nb_byte_read = read_size;
  }
  a2dp_lhdc_encoder_cb.stats.media_read_total_actual_reads_count++;
  *bytes_read = nb_byte_read;

  return true;
}

static std::string quality_mode_index_to_name(uint32_t quality_mode_index) {
  switch (quality_mode_index) {
    case LHDC_QUALITY_AUTO:
      return "ABR";
    case LHDC_QUALITY_HIGH1:
      return "HIGH1_1000";
    case LHDC_QUALITY_HIGH:
      return "HIGH_900";
    case LHDC_QUALITY_MID:
      return "MID_500";
    case LHDC_QUALITY_LOW:
      return "LOW_400";
    case LHDC_QUALITY_LOW4:
      return "LOW_320";
    case LHDC_QUALITY_LOW3:
      return "LOW_256";
    case LHDC_QUALITY_LOW2:
      return "LOW_192";
    case LHDC_QUALITY_LOW1:
      return "LOW_160";
    case LHDC_QUALITY_LOW0:
      return "LOW_64";
    default:
      return "Unknown";
  }
}

void a2dp_vendor_lhdcv5_set_transmit_queue_length(size_t transmit_queue_length) {
  a2dp_lhdc_encoder_cb.TxQueueLength = transmit_queue_length;

  tA2DP_LHDCV5_ENCODER_PARAMS* p_encoder_params = &a2dp_lhdc_encoder_cb.lhdc_encoder_params;
  if (p_encoder_params->quality_mode_index == LHDC_QUALITY_AUTO &&
      a2dp_lhdc_encoder_cb.has_lhdc_handle && a2dp_lhdc_encoder_cb.lhdc_handle &&
      lhdcv5_adjust_bitrate_func) {
    int32_t lib_ret =
            lhdcv5_adjust_bitrate_func(a2dp_lhdc_encoder_cb.lhdc_handle, (uint32_t)transmit_queue_length);
    if (lib_ret != LHDC_FRET_SUCCESS) {
      log::debug("lhdcv5BT_adjust_bitrate returned {}", lib_ret);
    }
  }
}

void A2dpCodecConfigLhdcV5Source::debug_codec_dump(int fd) {
  a2dp_lhdcv5_encoder_stats_t* stats = &a2dp_lhdc_encoder_cb.stats;
  tA2DP_LHDCV5_ENCODER_PARAMS* p_encoder_params = &a2dp_lhdc_encoder_cb.lhdc_encoder_params;

  uint32_t lib_value = 0;
  int32_t lib_ret = 0;

  A2dpCodecConfig::debug_codec_dump(fd);

  dprintf(fd, "  Packet counts (expected/dropped)                        : %zu / %zu\n",
          (size_t)stats->media_read_total_expected_packets,
          (size_t)stats->media_read_total_dropped_packets);

  dprintf(fd, "  PCM read counts (expected/actual)                       : %zu / %zu\n",
          (size_t)stats->media_read_total_expected_reads_count,
          (size_t)stats->media_read_total_actual_reads_count);

  dprintf(fd, "  PCM read bytes (expected/actual)                        : %zu / %zu\n",
          (size_t)stats->media_read_total_expected_read_bytes,
          (size_t)stats->media_read_total_actual_read_bytes);

  dprintf(fd, "  LHDCV5 active slot / quality mode                       : %d / %s\n",
          a2dp_lhdc_active_slot,
          quality_mode_index_to_name(p_encoder_params->quality_mode_index).c_str());

  if (a2dp_lhdc_encoder_cb.has_lhdc_handle && a2dp_lhdc_encoder_cb.lhdc_handle &&
      lhdcv5_get_bitrate_func) {
    lib_ret = lhdcv5_get_bitrate_func(a2dp_lhdc_encoder_cb.lhdc_handle, &lib_value);
    if (lib_ret == LHDC_FRET_SUCCESS) {
      dprintf(fd, "  LHDCV5 transmission bitrate (Kbps)                      : %zu\n",
              (size_t)lib_value);
    }
  }

  dprintf(fd, "  LHDCV5 saved transmit queue length                      : %zu\n",
          (size_t)a2dp_lhdc_encoder_cb.TxQueueLength);
}
