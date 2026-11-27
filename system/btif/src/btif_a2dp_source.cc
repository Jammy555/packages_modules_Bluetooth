/******************************************************************************
 *
 *  Copyright 2016 The Android Open Source Project
 *  Copyright 2009-2012 Broadcom Corporation
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at:
 *
 *  http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 *
 ******************************************************************************/

#define LOG_TAG "bluetooth-a2dp"
#define ATRACE_TAG ATRACE_TAG_AUDIO

#include "btif_a2dp_source.h"

#include <base/functional/bind.h>
#include <bluetooth/log.h>
#include <bluetooth/metrics/os_metrics.h>
#include <bluetooth/types/address.h>
#include <bluetooth/types/bt_transport.h>
#include <com_android_bluetooth_flags.h>
#include <stdio.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
#include <iomanip>
#include <string>
#include <utility>
#include <vector>

#include "a2dp_api.h"
#include "a2dp_codec_api.h"
#include "audio_hal_interface/a2dp_encoding.h"
#include "avdt_api.h"
#include "bta_av_api.h"
#include "bta_av_ci.h"
#include "btif_a2dp_sharing.h"
#include "btif_av.h"
#include "btif_av_co.h"
#include "btif_common.h"
#include "btif_hf.h"
#include "btm_iso_api.h"
#include "common/message_loop_thread.h"
#include "common/repeating_timer.h"
#include "common/time_util.h"
#include "hardware/bt_av.h"
#include "main/shim/acl_api.h"
#include "osi/include/allocator.h"
#include "osi/include/fixed_queue.h"
#include "osi/include/wakelock.h"
#include "stack/include/a2dp_sbc_constants.h"
#include "stack/include/acl_api.h"
#include "stack/include/acl_api_types.h"
#include "stack/include/bt_hdr.h"
#include "stack/include/btm_client_interface.h"
#include "stack/include/btm_status.h"
#include "stack/include/hcidefs.h"
#include "stack/include/main_thread.h"

#ifdef __ANDROID__
#include <cutils/trace.h>
#endif

using bluetooth::audio::a2dp::Status;
using bluetooth::common::RepeatingTimer;
using namespace bluetooth;

// Weak fallback for isolated test targets that compile btif_a2dp_source without btif_a2dp_sharing
__attribute__((weak)) int btif_a2dp_sharing_get_channel_mode(const RawAddress& /* bd_addr */) {
  return A2DP_SHARING_CH_STEREO;
}

/**
 * The typical runlevel of the tx queue size is ~1 buffer
 * but due to link flow control or thread preemption in lower
 * layers we might need to temporarily buffer up data.
 */
#define MAX_OUTPUT_A2DP_FRAME_QUEUE_SZ (MAX_PCM_FRAME_NUM_PER_TICK * 2)

class SchedulingStats {
public:
  SchedulingStats() { Reset(); }
  void Reset() {
    total_updates = 0;
    last_update_us = 0;
    overdue_scheduling_count = 0;
    total_overdue_scheduling_delta_us = 0;
    max_overdue_scheduling_delta_us = 0;
    premature_scheduling_count = 0;
    total_premature_scheduling_delta_us = 0;
    max_premature_scheduling_delta_us = 0;
    exact_scheduling_count = 0;
    total_scheduling_time_us = 0;
  }

  // Counter for total updates
  size_t total_updates;

  // Last update timestamp (in us)
  uint64_t last_update_us;

  // Counter for overdue scheduling
  size_t overdue_scheduling_count;

  // Accumulated overdue scheduling deviations (in us)
  uint64_t total_overdue_scheduling_delta_us;

  // Max. overdue scheduling delta time (in us)
  uint64_t max_overdue_scheduling_delta_us;

  // Counter for premature scheduling
  size_t premature_scheduling_count;

  // Accumulated premature scheduling deviations (in us)
  uint64_t total_premature_scheduling_delta_us;

  // Max. premature scheduling delta time (in us)
  uint64_t max_premature_scheduling_delta_us;

  // Counter for exact scheduling
  size_t exact_scheduling_count;

  // Accumulated and counted scheduling time (in us)
  uint64_t total_scheduling_time_us;
};

class BtifMediaStats {
public:
  BtifMediaStats() { Reset(); }
  void Reset() {
    session_start_us = 0;
    session_end_us = 0;
    tx_queue_enqueue_stats.Reset();
    tx_queue_dequeue_stats.Reset();
    tx_queue_total_frames = 0;
    tx_queue_max_frames_per_packet = 0;
    tx_queue_total_queueing_time_us = 0;
    tx_queue_max_queueing_time_us = 0;
    tx_queue_total_readbuf_calls = 0;
    tx_queue_last_readbuf_us = 0;
    tx_queue_total_flushed_messages = 0;
    tx_queue_last_flushed_us = 0;
    tx_queue_total_dropped_messages = 0;
    tx_queue_max_dropped_messages = 0;
    tx_queue_dropouts = 0;
    tx_queue_last_dropouts_us = 0;
    media_read_total_underflow_bytes = 0;
    media_read_total_underflow_count = 0;
    media_read_last_underflow_us = 0;
    codec_index = -1;
  }

  uint64_t session_start_us;
  uint64_t session_end_us;

  SchedulingStats tx_queue_enqueue_stats;
  SchedulingStats tx_queue_dequeue_stats;

  size_t tx_queue_total_frames;
  size_t tx_queue_max_frames_per_packet;

  uint64_t tx_queue_total_queueing_time_us;
  uint64_t tx_queue_max_queueing_time_us;

  size_t tx_queue_total_readbuf_calls;
  uint64_t tx_queue_last_readbuf_us;

  size_t tx_queue_total_flushed_messages;
  uint64_t tx_queue_last_flushed_us;

  size_t tx_queue_total_dropped_messages;
  size_t tx_queue_max_dropped_messages;
  size_t tx_queue_dropouts;
  uint64_t tx_queue_last_dropouts_us;

  size_t media_read_total_underflow_bytes;
  size_t media_read_total_underflow_count;
  uint64_t media_read_last_underflow_us;

  int codec_index = -1;
};

class BtifA2dpSource {
public:
  enum RunState { kStateOff, kStateStartingUp, kStateRunning, kStateShuttingDown };

  BtifA2dpSource()
      : tx_audio_queue(nullptr),
        tx_sharing_audio_queue(nullptr),
        tx_flush(false),
        sw_audio_is_encoding(false),
        encoder_interface(nullptr),
        encoder_interval_ms(0),
        encoder_peer_params{},
        pcm_bits_per_sample(16),
        pcm_channel_count(2),
        sharing_slot_initialized(false),
        sharing_slot_needs_flush(false),
        state_(kStateOff) {}

  void Reset() {
    fixed_queue_free(tx_audio_queue, nullptr);
    tx_audio_queue = nullptr;
    tx_flush = false;
    if (!com_android_bluetooth_flags_ref_counted_native_wakelock() ||
        btif_a2dp_source_is_streaming()) {
      media_alarm.CancelAndWait();
      wakelock_release();
    }
    if (sharing_slot_initialized && encoder_interface != nullptr &&
        encoder_interface->select_slot != nullptr) {
      encoder_interface->select_slot(1);
      encoder_interface->encoder_cleanup();
      encoder_interface->select_slot(0);
    }
    sharing_slot_initialized = false;
    sharing_slot_needs_flush.store(false);
    fixed_queue_free(tx_sharing_audio_queue, osi_free);
    tx_sharing_audio_queue = nullptr;
    encoder_interface = nullptr;
    encoder_interval_ms = 0;
    encoder_peer_params = {};
    pcm_bits_per_sample = 16;
    pcm_channel_count = 2;
    stats.Reset();
    accumulated_stats.Reset();
    state_ = kStateOff;
  }

  BtifA2dpSource::RunState State() const { return state_; }
  std::string StateStr() const {
    switch (state_) {
      case kStateOff:
        return "STATE_OFF";
      case kStateStartingUp:
        return "STATE_STARTING_UP";
      case kStateRunning:
        return "STATE_RUNNING";
      case kStateShuttingDown:
        return "STATE_SHUTTING_DOWN";
    }
  }

  void SetState(BtifA2dpSource::RunState state) { state_ = state; }

  fixed_queue_t* tx_audio_queue;
  fixed_queue_t* tx_sharing_audio_queue;
  bool tx_flush; /* Discards any outgoing data when true */
  bool sw_audio_is_encoding;
  RepeatingTimer media_alarm;
  const tA2DP_ENCODER_INTERFACE* encoder_interface;
  uint64_t encoder_interval_ms; /* Local copy of the encoder interval */
  tA2DP_ENCODER_INIT_PEER_PARAMS encoder_peer_params;
  int pcm_bits_per_sample;
  int pcm_channel_count;
  bool sharing_slot_initialized;
  std::atomic<bool> sharing_slot_needs_flush;
  BtifMediaStats stats;
  BtifMediaStats accumulated_stats;

private:
  BtifA2dpSource::RunState state_;
};

/// Source worker thread created to run the CPU heavy encoder calls.
/// Exactly three functions are executed on this thread:
///   - btif_a2dp_source_audio_handle_timer
///   - btif_a2dp_source_read_callback
///   - btif_a2dp_source_enqueue_callback
static bluetooth::common::MessageLoopThread btif_a2dp_source_thread(
        "bt_a2dp_source_worker_thread", bluetooth::os::Thread::Priority::REAL_TIME);

static BtifA2dpSource btif_a2dp_source_cb;
static uint8_t btif_a2dp_source_dynamic_audio_buffer_size = MAX_OUTPUT_A2DP_FRAME_QUEUE_SZ;

struct StagedEncodedPacket {
  BT_HDR* p_buf;
  size_t frames_n;
};

// Worker-thread-only per-tick state for AudioShare independent per-headset L/R channel routing.
struct SharingTickState {
  bool dual_pass = false;
  int pass = 0;  // 0 = active sink, 1 = sharing sink
  int active_mode = A2DP_SHARING_CH_STEREO;
  int sharing_mode = A2DP_SHARING_CH_STEREO;
  std::vector<uint8_t> raw_pcm;
  std::vector<uint32_t> read_sizes;
  size_t replay_read_idx = 0;
  size_t replay_pcm_offset = 0;
  std::vector<StagedEncodedPacket> pass0_packets;
  std::vector<BT_HDR*> pass1_packets;

  void ResetForTick(bool is_dual, int act_mode, int shr_mode) {
    dual_pass = is_dual;
    pass = 0;
    active_mode = act_mode;
    sharing_mode = shr_mode;
    raw_pcm.clear();
    read_sizes.clear();
    replay_read_idx = 0;
    replay_pcm_offset = 0;
    pass0_packets.clear();
    pass1_packets.clear();
  }
};

static SharingTickState s_sharing_tick;

// In-place overflow-safe Stereo -> Mono-bud routing for 16-bit, 24-bit packed LE, and 32-bit PCM.
// Mode 0: Stereo (no-op)
// Mode 1: Left bud only (Right muted; safe (L+R)/2 mono on Left, Right = 0)
// Mode 2: Right bud only (Left muted; safe (L+R)/2 mono on Right, Left = 0)
static void apply_channel_mode_pcm(uint8_t* p_buf, uint32_t len, int bits_per_sample,
                                   int channel_count, int mode) {
  if (p_buf == nullptr || len == 0 || channel_count != 2 || mode == A2DP_SHARING_CH_STEREO) {
    return;
  }
  if (mode != A2DP_SHARING_CH_LEFT_ONLY && mode != A2DP_SHARING_CH_RIGHT_ONLY) {
    return;
  }

  if (bits_per_sample == 16) {
    constexpr size_t kFrameBytes = 4;
    const size_t limit = len - (len % kFrameBytes);
    for (size_t off = 0; off < limit; off += kFrameBytes) {
      int16_t l = 0;
      int16_t r = 0;
      std::memcpy(&l, p_buf + off, sizeof(int16_t));
      std::memcpy(&r, p_buf + off + 2, sizeof(int16_t));
      int16_t mono = static_cast<int16_t>((static_cast<int32_t>(l) + static_cast<int32_t>(r)) / 2);
      int16_t out_l = (mode == A2DP_SHARING_CH_LEFT_ONLY) ? mono : 0;
      int16_t out_r = (mode == A2DP_SHARING_CH_RIGHT_ONLY) ? mono : 0;
      std::memcpy(p_buf + off, &out_l, sizeof(int16_t));
      std::memcpy(p_buf + off + 2, &out_r, sizeof(int16_t));
    }
  } else if (bits_per_sample == 24) {
    constexpr size_t kFrameBytes = 6;
    const size_t limit = len - (len % kFrameBytes);
    for (size_t off = 0; off < limit; off += kFrameBytes) {
      const uint8_t* pl = p_buf + off;
      const uint8_t* pr = p_buf + off + 3;
      uint32_t ul = static_cast<uint32_t>(pl[0]) | (static_cast<uint32_t>(pl[1]) << 8) |
                    (static_cast<uint32_t>(pl[2]) << 16);
      if (ul & 0x00800000u) {
        ul |= 0xFF000000u;
      }
      uint32_t ur = static_cast<uint32_t>(pr[0]) | (static_cast<uint32_t>(pr[1]) << 8) |
                    (static_cast<uint32_t>(pr[2]) << 16);
      if (ur & 0x00800000u) {
        ur |= 0xFF000000u;
      }
      int32_t mono = (static_cast<int32_t>(ul) + static_cast<int32_t>(ur)) / 2;
      uint32_t um = static_cast<uint32_t>(mono);
      if (mode == A2DP_SHARING_CH_LEFT_ONLY) {
        p_buf[off + 0] = static_cast<uint8_t>(um & 0xFFu);
        p_buf[off + 1] = static_cast<uint8_t>((um >> 8) & 0xFFu);
        p_buf[off + 2] = static_cast<uint8_t>((um >> 16) & 0xFFu);
        p_buf[off + 3] = 0;
        p_buf[off + 4] = 0;
        p_buf[off + 5] = 0;
      } else {
        p_buf[off + 0] = 0;
        p_buf[off + 1] = 0;
        p_buf[off + 2] = 0;
        p_buf[off + 3] = static_cast<uint8_t>(um & 0xFFu);
        p_buf[off + 4] = static_cast<uint8_t>((um >> 8) & 0xFFu);
        p_buf[off + 5] = static_cast<uint8_t>((um >> 16) & 0xFFu);
      }
    }
  } else if (bits_per_sample == 32) {
    constexpr size_t kFrameBytes = 8;
    const size_t limit = len - (len % kFrameBytes);
    for (size_t off = 0; off < limit; off += kFrameBytes) {
      int32_t l = 0;
      int32_t r = 0;
      std::memcpy(&l, p_buf + off, sizeof(int32_t));
      std::memcpy(&r, p_buf + off + 4, sizeof(int32_t));
      int32_t mono = static_cast<int32_t>((static_cast<int64_t>(l) + static_cast<int64_t>(r)) / 2);
      int32_t out_l = (mode == A2DP_SHARING_CH_LEFT_ONLY) ? mono : 0;
      int32_t out_r = (mode == A2DP_SHARING_CH_RIGHT_ONLY) ? mono : 0;
      std::memcpy(p_buf + off, &out_l, sizeof(int32_t));
      std::memcpy(p_buf + off + 4, &out_r, sizeof(int32_t));
    }
  }
}

static void btif_a2dp_source_cleanup_sharing_slot(void) {
  if (btif_a2dp_source_cb.sharing_slot_initialized &&
      btif_a2dp_source_cb.encoder_interface != nullptr &&
      btif_a2dp_source_cb.encoder_interface->select_slot != nullptr) {
    btif_a2dp_source_cb.encoder_interface->select_slot(1);
    btif_a2dp_source_cb.encoder_interface->encoder_cleanup();
    btif_a2dp_source_cb.encoder_interface->select_slot(0);
  }
  btif_a2dp_source_cb.sharing_slot_initialized = false;
  btif_a2dp_source_cb.sharing_slot_needs_flush.store(false);
  if (btif_a2dp_source_cb.tx_sharing_audio_queue != nullptr) {
    fixed_queue_flush(btif_a2dp_source_cb.tx_sharing_audio_queue, osi_free);
  }
}

static void btif_a2dp_source_init_delayed(void);
static bool btif_a2dp_source_startup(void);
static void btif_a2dp_source_startup_delayed(void);
static void btif_a2dp_source_start_session_delayed(const RawAddress& peer_address,
                                                   std::promise<void> start_session_promise);
static void btif_a2dp_source_audio_tx_start_event(void);
static void btif_a2dp_source_audio_tx_stop_event(void);
static void btif_a2dp_source_audio_tx_flush_event(void);
// Set up the A2DP Source codec, and prepare the encoder.
// The peer address is |peer_addr|.
// This function should be called prior to starting A2DP streaming.
static void btif_a2dp_source_setup_codec(const RawAddress& peer_addr);
static void btif_a2dp_source_cleanup_codec_delayed();
static void btif_a2dp_source_encoder_user_config_update_event(
        const RawAddress& peer_address,
        const std::vector<btav_a2dp_codec_config_t>& codec_user_preferences,
        std::promise<void> peer_ready_promise);
static void btif_a2dp_source_audio_feeding_update_event(
        const btav_a2dp_codec_config_t& codec_audio_config);
static bool btif_a2dp_source_audio_tx_flush_req(void);
static void btif_a2dp_source_audio_handle_timer(void);
static uint32_t btif_a2dp_source_read_callback(uint8_t* p_buf, uint32_t len);
static bool btif_a2dp_source_enqueue_callback(BT_HDR* p_buf, size_t frames_n, uint32_t bytes_read);
static void update_scheduling_stats(SchedulingStats* stats, uint64_t now_us,
                                    uint64_t expected_delta);
// Update the A2DP Source related metrics.
// This function should be called before collecting the metrics.
static void btif_a2dp_source_update_metrics(void);

static void btif_a2dp_source_accumulate_scheduling_stats(SchedulingStats* src,
                                                         SchedulingStats* dst) {
  dst->total_updates += src->total_updates;
  dst->last_update_us = src->last_update_us;
  dst->overdue_scheduling_count += src->overdue_scheduling_count;
  dst->total_overdue_scheduling_delta_us += src->total_overdue_scheduling_delta_us;
  dst->max_overdue_scheduling_delta_us =
          std::max(dst->max_overdue_scheduling_delta_us, src->max_overdue_scheduling_delta_us);
  dst->premature_scheduling_count += src->premature_scheduling_count;
  dst->total_premature_scheduling_delta_us += src->total_premature_scheduling_delta_us;
  dst->max_premature_scheduling_delta_us =
          std::max(dst->max_premature_scheduling_delta_us, src->max_premature_scheduling_delta_us);
  dst->exact_scheduling_count += src->exact_scheduling_count;
  dst->total_scheduling_time_us += src->total_scheduling_time_us;
}

static void btif_a2dp_source_accumulate_stats(BtifMediaStats* src, BtifMediaStats* dst) {
  dst->tx_queue_total_frames += src->tx_queue_total_frames;
  dst->tx_queue_max_frames_per_packet =
          std::max(dst->tx_queue_max_frames_per_packet, src->tx_queue_max_frames_per_packet);
  dst->tx_queue_total_queueing_time_us += src->tx_queue_total_queueing_time_us;
  dst->tx_queue_max_queueing_time_us =
          std::max(dst->tx_queue_max_queueing_time_us, src->tx_queue_max_queueing_time_us);
  dst->tx_queue_total_readbuf_calls += src->tx_queue_total_readbuf_calls;
  dst->tx_queue_last_readbuf_us = src->tx_queue_last_readbuf_us;
  dst->tx_queue_total_flushed_messages += src->tx_queue_total_flushed_messages;
  dst->tx_queue_last_flushed_us = src->tx_queue_last_flushed_us;
  dst->tx_queue_total_dropped_messages += src->tx_queue_total_dropped_messages;
  dst->tx_queue_max_dropped_messages =
          std::max(dst->tx_queue_max_dropped_messages, src->tx_queue_max_dropped_messages);
  dst->tx_queue_dropouts += src->tx_queue_dropouts;
  dst->tx_queue_last_dropouts_us = src->tx_queue_last_dropouts_us;
  dst->media_read_total_underflow_bytes += src->media_read_total_underflow_bytes;
  dst->media_read_total_underflow_count += src->media_read_total_underflow_count;
  dst->media_read_last_underflow_us = src->media_read_last_underflow_us;
  if (dst->codec_index < 0) {
    dst->codec_index = src->codec_index;
  }
  btif_a2dp_source_accumulate_scheduling_stats(&src->tx_queue_enqueue_stats,
                                               &dst->tx_queue_enqueue_stats);
  btif_a2dp_source_accumulate_scheduling_stats(&src->tx_queue_dequeue_stats,
                                               &dst->tx_queue_dequeue_stats);
  src->Reset();
}

bool btif_a2dp_source_init(void) {
  log::info("");

  // Start A2DP Source media task
  btif_a2dp_source_thread.StartUp();

  if (com_android_bluetooth_flags_a2dp_source_null_fixed_queue()) {
    if (!btif_a2dp_source_thread.EnableRealTimeScheduling()) {
#if defined(__ANDROID__)
      log::warn("unable to enable real time scheduling");
#endif
    }
  }

  do_in_main_thread(base::BindOnce(&btif_a2dp_source_init_delayed));
  return true;
}

class A2dpStreamCallbacks : public bluetooth::audio::a2dp::StreamCallbacks {
  Status StartStream(bool low_latency) const override {
    // Check if a phone call is currently active.
    if (!bluetooth::headset::IsCallIdle()) {
      log::error("unable to start stream: call is active");
      return Status::FAILURE;
    }

    // Check if LE Audio is currently active.
    if (hci::IsoManager::GetInstance()->GetNumberOfActiveIso() > 0) {
      log::error("unable to start stream: LEA is active");
      return Status::FAILURE;
    }

    // Check if the stream has already been started.
    if (btif_av_stream_started_ready(A2dpType::kSource)) {
      log::verbose("stream is already started");
      return Status::SUCCESS;
    }

    // Check if the stream is ready to start.
    if (!btif_av_stream_ready(A2dpType::kSource)) {
      log::error("unable to start stream: not ready");
      return Status::FAILURE;
    }

    // Check if codec needs to be switched prior to stream start.
    invoke_switch_codec_cb(low_latency);

    // Post start event. The start request is pending, completion will be
    // notified to bluetooth::audio::a2dp::ack_stream_started.
    btif_av_stream_start_with_latency(low_latency);
    return Status::PENDING;
  }

  Status SuspendStream() const override {
    // Check if the stream is already suspended.
    if (!btif_av_stream_started_ready(A2dpType::kSource)) {
      btif_av_clear_remote_suspend_flag(A2dpType::kSource);
      log::verbose("stream is already suspended");
      return Status::SUCCESS;
    }

    // Post suspend event. The suspend request is pending, completion will
    // be notified to bluetooth::audio::a2dp::ack_stream_suspended.
    btif_av_stream_suspend();
    return Status::PENDING;
  }

  Status StopStream() const override {
    // Check if the stream is already suspended.
    if (!btif_av_stream_started_ready(A2dpType::kSource)) {
      btif_av_clear_remote_suspend_flag(A2dpType::kSource);
      log::verbose("stream is already stopped");
      return Status::SUCCESS;
    }

    // Post stop event. The stop request is pending, but completion is not
    // notified to the HAL.
    btif_av_stream_stop(RawAddress::kEmpty);
    return Status::PENDING;
  }

  Status SetLatencyMode(bool low_latency) const override {
    invoke_switch_buffer_size_cb(low_latency);
    btif_av_set_low_latency(low_latency);
    return Status::SUCCESS;
  }
};

static const A2dpStreamCallbacks a2dp_stream_callbacks;

static void btif_a2dp_source_init_delayed(void) {
  log::info("");
  // When codec extensibility is enabled in the audio HAL interface,
  // the provider needs to be initialized earlier in order to ensure
  // get_a2dp_configuration and parse_a2dp_configuration can be
  // invoked before the stream is started.
  bluetooth::audio::a2dp::init(get_main_thread(), &a2dp_stream_callbacks,
                               btif_av_is_a2dp_offload_enabled());
}

static bool btif_a2dp_source_startup(void) {
  log::info("state={}", btif_a2dp_source_cb.StateStr());

  if (btif_a2dp_source_cb.State() != BtifA2dpSource::kStateOff) {
    log::error("A2DP Source media task already running");
    return false;
  }

  btif_a2dp_source_cb.Reset();
  btif_a2dp_source_cb.SetState(BtifA2dpSource::kStateStartingUp);
  btif_a2dp_source_cb.tx_audio_queue = fixed_queue_new(SIZE_MAX);
  btif_a2dp_source_cb.tx_sharing_audio_queue = fixed_queue_new(SIZE_MAX);

  if (com_android_bluetooth_flags_a2dp_source_null_fixed_queue()) {
    if (!bluetooth::audio::a2dp::init(get_main_thread(), &a2dp_stream_callbacks,
                                      btif_av_is_a2dp_offload_enabled())) {
      log::warn("Failed to setup the bluetooth audio HAL");
    }
    btif_a2dp_source_cb.SetState(BtifA2dpSource::kStateRunning);
  } else {
    // Schedule the rest of the operations
    do_in_main_thread(base::BindOnce(&btif_a2dp_source_startup_delayed));
  }

  return true;
}

static void btif_a2dp_source_startup_delayed() {
  log::info("state={}", btif_a2dp_source_cb.StateStr());

  if (!btif_a2dp_source_thread.EnableRealTimeScheduling()) {
#if defined(__ANDROID__)
    log::fatal("unable to enable real time scheduling");
#endif
  }
  if (!bluetooth::audio::a2dp::init(get_main_thread(), &a2dp_stream_callbacks,
                                    btif_av_is_a2dp_offload_enabled())) {
    log::warn("Failed to setup the bluetooth audio HAL");
  }
  btif_a2dp_source_cb.SetState(BtifA2dpSource::kStateRunning);
}

bool btif_a2dp_source_start_session(const RawAddress& peer_address,
                                    std::promise<void> peer_ready_promise) {
  log::info("peer_address={} state={}", peer_address, btif_a2dp_source_cb.StateStr());

  btif_a2dp_source_audio_tx_flush_req();

  if (do_in_main_thread(base::BindOnce(&btif_a2dp_source_start_session_delayed, peer_address,
                                       std::move(peer_ready_promise))) != BT_STATUS_SUCCESS) {
    log::fatal("peer_address={} state={} fails to context switch", peer_address,
               btif_a2dp_source_cb.StateStr());
    return false;
  }

  return true;
}

static void btif_a2dp_source_start_session_delayed(const RawAddress& peer_address,
                                                   std::promise<void> peer_ready_promise) {
  log::info("peer_address={} state={}", peer_address, btif_a2dp_source_cb.StateStr());

  btif_a2dp_source_setup_codec(peer_address);

  if (btif_a2dp_source_cb.State() != BtifA2dpSource::kStateRunning) {
    log::error("A2DP Source media task is not running");
    peer_ready_promise.set_value();
    return;
  }

  if (bluetooth::audio::a2dp::is_hal_enabled()) {
    bluetooth::audio::a2dp::start_session();
    bluetooth::audio::a2dp::set_remote_delay(btif_av_get_audio_delay(A2dpType::kSource));
  }

  peer_ready_promise.set_value();
}

bool btif_a2dp_source_restart_session(const RawAddress& old_peer_address,
                                      const RawAddress& new_peer_address,
                                      std::promise<void> peer_ready_promise) {
  log::info("old_peer_address={} new_peer_address={} state={}", old_peer_address, new_peer_address,
            btif_a2dp_source_cb.StateStr());

  log::assert_that(!new_peer_address.IsEmpty(), "assert failed: !new_peer_address.IsEmpty()");

  // Must stop first the audio streaming.
  btif_a2dp_source_stop_audio_req();

  // If the old active peer was valid, end the old session.
  // Otherwise, time to startup the A2DP Source processing.
  if (!old_peer_address.IsEmpty()) {
    btif_a2dp_source_end_session(old_peer_address);
  } else {
    btif_a2dp_source_startup();
  }

  // Start the session.
  btif_a2dp_source_start_session(new_peer_address, std::move(peer_ready_promise));
  // If audio was streaming before, DON'T start audio streaming, but leave the
  // control to the audio HAL.
  return true;
}

void btif_a2dp_source_reinit_encoder(const RawAddress& peer_address,
                                     std::promise<void> peer_ready_promise) {
  log::info("peer_address={} state={}", peer_address, btif_a2dp_source_cb.StateStr());

  // Runs on the thread of the encoding timer, so no encode is in flight.
  btif_a2dp_source_thread.DoInThread(base::BindOnce(
          [](const RawAddress& peer_address, std::promise<void> peer_ready_promise) {
            btif_a2dp_source_setup_codec(peer_address);
            peer_ready_promise.set_value();
          },
          peer_address, std::move(peer_ready_promise)));
}

bool btif_a2dp_source_end_session(const RawAddress& peer_address) {
  log::info("peer_address={} state={}", peer_address, btif_a2dp_source_cb.StateStr());

  // Must stop first the audio streaming.
  btif_a2dp_source_stop_audio_req();

  do_in_main_thread(base::BindOnce(&btif_a2dp_source_cleanup_codec_delayed));

  if ((btif_a2dp_source_cb.State() == BtifA2dpSource::kStateRunning) ||
      (btif_a2dp_source_cb.State() == BtifA2dpSource::kStateShuttingDown)) {
    btif_av_stream_stop(peer_address);
  } else {
    log::error("A2DP Source media task is not running");
  }

  if (bluetooth::audio::a2dp::is_hal_enabled()) {
    bluetooth::audio::a2dp::end_session();
  }

  return true;
}

void btif_a2dp_source_allow_low_latency_audio(bool allowed) {
  log::info("allowed={}", allowed);

  do_in_main_thread(
          base::BindOnce(bluetooth::audio::a2dp::set_audio_low_latency_mode_allowed, allowed));
}

void btif_a2dp_source_shutdown(std::promise<void> shutdown_complete_promise) {
  log::info("state={}", btif_a2dp_source_cb.StateStr());

  if ((btif_a2dp_source_cb.State() == BtifA2dpSource::kStateOff) ||
      (btif_a2dp_source_cb.State() == BtifA2dpSource::kStateShuttingDown)) {
    return;
  }

  // Make sure no channels are restarted while shutting down.
  btif_a2dp_source_cb.SetState(BtifA2dpSource::kStateShuttingDown);

  // Stop the timer.
  if (!com_android_bluetooth_flags_ref_counted_native_wakelock() ||
      btif_a2dp_source_is_streaming()) {
    btif_a2dp_source_cb.media_alarm.CancelAndWait();
    wakelock_release();
  }

  bluetooth::audio::a2dp::cleanup();

  btif_a2dp_source_cleanup_sharing_slot();
  fixed_queue_free(btif_a2dp_source_cb.tx_sharing_audio_queue, osi_free);
  btif_a2dp_source_cb.tx_sharing_audio_queue = nullptr;

  fixed_queue_free(btif_a2dp_source_cb.tx_audio_queue, nullptr);
  btif_a2dp_source_cb.tx_audio_queue = nullptr;

  btif_a2dp_source_cb.SetState(BtifA2dpSource::kStateOff);

  shutdown_complete_promise.set_value();
}

void btif_a2dp_source_cleanup(void) {
  log::info("state={}", btif_a2dp_source_cb.StateStr());

  // Make sure the source is shutdown
  std::promise<void> shutdown_complete_promise;
  btif_a2dp_source_shutdown(std::move(shutdown_complete_promise));

  // Exit the thread
  btif_a2dp_source_thread.ShutDown();
}

// This runs on worker thread
bool btif_a2dp_source_is_streaming(void) { return btif_a2dp_source_cb.media_alarm.IsScheduled(); }

/// Return the MTU for the active peer audio connection.
static uint16_t btif_a2dp_get_peer_mtu(A2dpCodecConfig* a2dp_config) {
  uint8_t codec_info[AVDT_CODEC_SIZE];
  a2dp_config->copyOutOtaCodecConfig(codec_info);

  RawAddress peer_addr = btif_av_source_active_peer();
  tA2DP_ENCODER_INIT_PEER_PARAMS peer_params;
  bta_av_co_get_peer_params(peer_addr, &peer_params);
  uint16_t peer_mtu = peer_params.peer_mtu;
  uint16_t effective_mtu = bta_av_co_get_encoder_effective_frame_size(peer_addr);

  if (!bluetooth::audio::a2dp::is_hal_offloading()) {
    if (effective_mtu > 0 && effective_mtu < peer_mtu) {
      peer_mtu = effective_mtu;
    }
  } else if (peer_params.is_peer_edr && !peer_params.peer_supports_3mbps) {
    // For hardware offload on 2 Mbps EDR links (e.g. 2-DH5 only), restrict MTU
    // to prevent hardware DSP encoders from overflowing single-packet budgets.
    if (peer_mtu > MAX_2MBPS_AVDTP_MTU) {
      peer_mtu = MAX_2MBPS_AVDTP_MTU;
    }
  }

  // b/188020925
  // When SBC headsets report middle quality bitpool under a larger MTU, we
  // reduce the packet size to prevent the hardware encoder from putting too
  // many frames in one packet.
  if (a2dp_config->codecIndex() == BTAV_A2DP_CODEC_INDEX_SOURCE_SBC &&
      codec_info[2] /* maxBitpool */ <= A2DP_SBC_BITPOOL_MIDDLE_QUALITY) {
    peer_mtu = MAX_2MBPS_AVDTP_MTU;
  }

  // b/177205770
  // Fix the MTU value not to be greater than an AVDTP packet, so the data
  // encoded by A2DP hardware encoder can be fitted into one AVDTP packet
  // without fragmented
  if (peer_mtu > MAX_3MBPS_AVDTP_MTU) {
    peer_mtu = MAX_3MBPS_AVDTP_MTU;
  }

  return peer_mtu;
}

static void btif_a2dp_source_setup_codec(const RawAddress& peer_address) {
  log::info("peer_address={} state={}", peer_address, btif_a2dp_source_cb.StateStr());

  tA2DP_ENCODER_INIT_PEER_PARAMS peer_params;
  bta_av_co_get_peer_params(peer_address, &peer_params);
  if (!bta_av_co_set_active_source_peer(peer_address)) {
    log::error("Cannot stream audio: cannot set active peer to {}", peer_address);
    return;
  }

  const tA2DP_ENCODER_INTERFACE* encoder_interface = bta_av_co_get_encoder_interface(peer_address);
  if (encoder_interface == nullptr) {
    log::error("Cannot stream audio: no source encoder interface");
    return;
  }

  A2dpCodecConfig* a2dp_codec_config = bta_av_get_a2dp_current_codec();
  if (a2dp_codec_config == nullptr) {
    log::error("Cannot stream audio: current codec is not set");
    return;
  }

  // Clean up any existing sharing encoder slot before (re)initializing slot 0.
  btif_a2dp_source_cleanup_sharing_slot();
  if (encoder_interface->select_slot != nullptr) {
    encoder_interface->select_slot(0);
  }

  encoder_interface->encoder_init(&peer_params, a2dp_codec_config, btif_a2dp_source_read_callback,
                                  btif_a2dp_source_enqueue_callback);

  // Cache peer params and PCM feeding format for per-headset L/R channel routing and lazy slot 1 init.
  btif_a2dp_source_cb.encoder_peer_params = peer_params;
  btif_a2dp_source_cb.pcm_bits_per_sample = a2dp_codec_config->getAudioBitsPerSample();
  {
    uint8_t codec_info[AVDT_CODEC_SIZE];
    int channel_count = 2;
    if (a2dp_codec_config->copyOutOtaCodecConfig(codec_info)) {
      int ch = A2DP_GetTrackChannelCount(codec_info);
      if (ch > 0) {
        channel_count = ch;
      }
    }
    btif_a2dp_source_cb.pcm_channel_count = channel_count;
  }

  // Tell the controller the stream's peak bandwidth, as Qualcomm's stack does
  // (btif_a2dp_source_setup_codec, BTM_FlowSpec). 0 = adaptive bit rate: without it the
  // offloaded LDAC ABR stream stays at 990 kbps and the controller drops packets.
  uint16_t acl_handle =
          get_btm_client_interface().peer.BTM_GetHCIConnHandle(peer_address, BT_TRANSPORT_BR_EDR);
  if (acl_handle != HCI_INVALID_HANDLE) {
    const btav_a2dp_codec_config_t codec_config = a2dp_codec_config->getCodecConfig();
    uint32_t peak_bandwidth = 0;  // bytes/s
    switch (codec_config.codec_type) {
      case BTAV_A2DP_CODEC_INDEX_SOURCE_SBC:
        peak_bandwidth = 345000 / 8;
        break;
      case BTAV_A2DP_CODEC_INDEX_SOURCE_AAC:
        peak_bandwidth = a2dp_codec_config->getTrackBitRate() > 0
                ? a2dp_codec_config->getTrackBitRate() / 8
                : 320000 / 8;
        break;
      case BTAV_A2DP_CODEC_INDEX_SOURCE_APTX:
        peak_bandwidth = 380000 / 8;
        break;
      case BTAV_A2DP_CODEC_INDEX_SOURCE_APTX_HD:
        peak_bandwidth = 660000 / 8;
        break;
      case BTAV_A2DP_CODEC_INDEX_SOURCE_LDAC:
        // codec_specific_1 0 (default) and 1003 are ABR
        if (codec_config.codec_specific_1 != 0 && codec_config.codec_specific_1 % 10 != 3) {
          peak_bandwidth = a2dp_codec_config->getTrackBitRate() / 8;
        } else if (btif_av_is_a2dp_offload_enabled()) {
          // offloaded ABR runs at Standard quality (codec_status_qti.cc)
          bool is_44k = codec_config.sample_rate &
                        (BTAV_A2DP_CODEC_SAMPLE_RATE_44100 | BTAV_A2DP_CODEC_SAMPLE_RATE_88200);
          peak_bandwidth = (is_44k ? 606000 : 660000) / 8;
        }
        break;
      case BTAV_A2DP_CODEC_INDEX_SOURCE_LHDCV5:
      case BTAV_A2DP_CODEC_INDEX_SOURCE_LHDCV3:
        if ((codec_config.codec_specific_1 & 0xC000) == 0x8000 &&
            (codec_config.codec_specific_1 & 0xFF) != 9) {
          peak_bandwidth = a2dp_codec_config->getTrackBitRate() / 8;
        }
        break;
      default:  // aptX Adaptive and the rest adapt
        break;
    }
    log::info("flow spec: handle {:#x} peak bandwidth {} bytes/s", acl_handle, peak_bandwidth);
    bluetooth::shim::ACL_FlowSpecification(acl_handle, peak_bandwidth);
  }

  // Save a local copy of the encoder_interval_ms
  btif_a2dp_source_cb.encoder_interface = encoder_interface;
  btif_a2dp_source_cb.encoder_interval_ms =
          btif_a2dp_source_cb.encoder_interface->get_encoder_interval_ms();

  if (bluetooth::audio::a2dp::is_hal_enabled()) {
    bluetooth::audio::a2dp::ahal_codec_configuration config = {
            .peer_mtu = btif_a2dp_get_peer_mtu(a2dp_codec_config),
            .preferred_encoding_interval_us = bta_av_co_get_encoder_preferred_interval_us(),
            .codec_bitrate = a2dp_codec_config->getTrackBitRate(),
            .codec_config = a2dp_codec_config->getCodecConfig(),
    };
    a2dp_codec_config->copyOutOtaCodecConfig(config.codec_specific_information_elements);

    log::verbose("{}", config.ToString());

    bluetooth::audio::a2dp::setup_codec(config);
  }
}

static void btif_a2dp_source_cleanup_codec_delayed() {
  log::info("state={}", btif_a2dp_source_cb.StateStr());
  btif_a2dp_source_cleanup_sharing_slot();
  if (btif_a2dp_source_cb.encoder_interface != nullptr) {
    if (btif_a2dp_source_cb.encoder_interface->select_slot != nullptr) {
      btif_a2dp_source_cb.encoder_interface->select_slot(0);
    }
    btif_a2dp_source_cb.encoder_interface->encoder_cleanup();
    btif_a2dp_source_cb.encoder_interface = nullptr;
  }
}

void btif_a2dp_source_start_audio_req(void) {
  log::info("state={}", btif_a2dp_source_cb.StateStr());

  do_in_main_thread(base::BindOnce(&btif_a2dp_source_audio_tx_start_event));
}

void btif_a2dp_source_stop_audio_req(void) {
  log::info("state={}", btif_a2dp_source_cb.StateStr());

  do_in_main_thread(base::BindOnce(&btif_a2dp_source_audio_tx_stop_event));
}

void btif_a2dp_source_encoder_user_config_update_req(
        const RawAddress& peer_address,
        const std::vector<btav_a2dp_codec_config_t>& codec_user_preferences,
        std::promise<void> peer_ready_promise) {
  log::info("peer_address={} state={} {} codec_preference(s)", peer_address,
            btif_a2dp_source_cb.StateStr(), codec_user_preferences.size());

  if (do_in_main_thread(base::BindOnce(&btif_a2dp_source_encoder_user_config_update_event,
                                       peer_address, codec_user_preferences,
                                       std::move(peer_ready_promise))) != BT_STATUS_SUCCESS) {
    // cannot set promise but triggers crash
    log::fatal("peer_address={} state={} fails to context switch", peer_address,
               btif_a2dp_source_cb.StateStr());
  }
}

static void btif_a2dp_source_encoder_user_config_update_event(
        const RawAddress& peer_address,
        const std::vector<btav_a2dp_codec_config_t>& codec_user_preferences,
        std::promise<void> peer_ready_promise) {
  bool restart_output = false;
  bool success = false;
  for (auto codec_user_config : codec_user_preferences) {
    success = bta_av_co_set_codec_user_config(peer_address, codec_user_config, &restart_output);
    if (success) {
      log::info("peer_address={} state={} codec_preference=[{}] restart_output={}", peer_address,
                btif_a2dp_source_cb.StateStr(), codec_user_config.ToString(), restart_output);
      break;
    }
  }
  if (success && restart_output) {
    // Codec reconfiguration is in progress, and it is safe to unlock since
    // remaining tasks like starting audio session and reporting new codec
    // will be handled by BTA_AV_RECONFIG_EVT later.
    peer_ready_promise.set_value();
    return;
  }
  if (!success) {
    log::error("cannot update codec user configuration(s)");
  }
  if (!peer_address.IsEmpty() && peer_address == btif_av_source_active_peer()) {
    // No more actions needed with remote, and if succeed, user had changed the
    // config like the bits per sample only. Let's resume the session now.
    btif_a2dp_source_start_session(peer_address, std::move(peer_ready_promise));
  } else {
    // Unlock for non-active peer
    peer_ready_promise.set_value();
  }
}

void btif_a2dp_source_feeding_update_req(const btav_a2dp_codec_config_t& codec_audio_config) {
  log::info("state={}", btif_a2dp_source_cb.StateStr());
  do_in_main_thread(
          base::BindOnce(&btif_a2dp_source_audio_feeding_update_event, codec_audio_config));
}

static void btif_a2dp_source_audio_feeding_update_event(
        const btav_a2dp_codec_config_t& codec_audio_config) {
  log::info("state={}", btif_a2dp_source_cb.StateStr());
  if (!bta_av_co_set_codec_audio_config(codec_audio_config)) {
    log::error("cannot update codec audio feeding parameters");
  }
}

void btif_a2dp_source_on_idle(void) {
  log::info("state={}", btif_a2dp_source_cb.StateStr());
  if (btif_a2dp_source_cb.State() == BtifA2dpSource::kStateOff) {
    return;
  }

  /* Make sure media task is stopped */
  btif_a2dp_source_stop_audio_req();
}

void btif_a2dp_source_on_stopped(tBTA_AV_SUSPEND* p_av_suspend) {
  log::info("state={}", btif_a2dp_source_cb.StateStr());

  btif_a2dp_source_cb.sw_audio_is_encoding = false;

  // allow using this API for other (acknowledgement and stopping media task)
  // than suspend
  if (p_av_suspend != nullptr && p_av_suspend->status != BTA_AV_SUCCESS) {
    log::error("A2DP stop failed: status={}, initiator={}", p_av_suspend->status,
               p_av_suspend->initiator);
    if (p_av_suspend->initiator) {
      bluetooth::audio::a2dp::ack_stream_suspended(Status::FAILURE);
    }
  } else {
    bluetooth::audio::a2dp::ack_stream_suspended(Status::SUCCESS);
  }

  if (btif_a2dp_source_cb.State() == BtifA2dpSource::kStateOff) {
    return;
  }

  // ensure tx frames are immediately suspended
  btif_a2dp_source_cb.tx_flush = true;
  // ensure tx frames are immediately flushed
  btif_a2dp_source_audio_tx_flush_req();

  // request to stop media task
  btif_a2dp_source_stop_audio_req();

  // once software stream is fully stopped we will ack back
}

void btif_a2dp_source_on_suspended(tBTA_AV_SUSPEND* p_av_suspend) {
  log::info("state={}", btif_a2dp_source_cb.StateStr());

  if (btif_a2dp_source_cb.State() == BtifA2dpSource::kStateOff) {
    return;
  }

  log::assert_that(p_av_suspend != nullptr, "Suspend result could not be nullptr");

  // check for status failures
  if (p_av_suspend->status != BTA_AV_SUCCESS) {
    log::warn("A2DP suspend failed: status={}, initiator={}", p_av_suspend->status,
              p_av_suspend->initiator);
    if (p_av_suspend->initiator) {
      bluetooth::audio::a2dp::ack_stream_suspended(Status::FAILURE);
    }
  } else if (btif_av_is_a2dp_offload_running()) {
    bluetooth::audio::a2dp::ack_stream_suspended(Status::SUCCESS);
  }

  // ensure tx frames are immediately suspended
  btif_a2dp_source_cb.tx_flush = true;

  // stop timer tick
  btif_a2dp_source_stop_audio_req();

  // once software stream is fully stopped we will ack back
}

/* when true media task discards any tx frames */
void btif_a2dp_source_set_tx_flush(bool enable) {
  log::info("enable={} state={}", enable, btif_a2dp_source_cb.StateStr());
  btif_a2dp_source_cb.tx_flush = enable;
}

static void btif_a2dp_source_audio_tx_start_event(void) {
  log::info("is_streaming={} state={}", btif_a2dp_source_is_streaming(),
            btif_a2dp_source_cb.StateStr());

  btif_a2dp_source_cb.stats.Reset();
  btif_a2dp_source_cb.stats.session_start_us = bluetooth::common::time_get_os_boottime_us();
  btif_a2dp_source_cb.stats.session_end_us = 0;

  A2dpCodecConfig* codec_config = bta_av_get_a2dp_current_codec();
  if (codec_config != nullptr) {
    btif_a2dp_source_cb.stats.codec_index = codec_config->codecIndex();
  }

  if (btif_av_is_a2dp_offload_running()) {
    return;
  }

  log::assert_that(btif_a2dp_source_cb.encoder_interface != nullptr,
                   "assert failed: btif_a2dp_source_cb.encoder_interface != nullptr");

  log::info("starting media encoder timer with interval {}ms",
            btif_a2dp_source_cb.encoder_interface->get_encoder_interval_ms());

  wakelock_acquire();
  btif_a2dp_source_cleanup_sharing_slot();
  if (btif_a2dp_source_cb.encoder_interface->select_slot != nullptr) {
    btif_a2dp_source_cb.encoder_interface->select_slot(0);
  }
  btif_a2dp_source_cb.encoder_interface->feeding_reset();
  btif_a2dp_source_cb.tx_flush = false;
  btif_a2dp_source_cb.sw_audio_is_encoding = true;
  btif_a2dp_source_cb.media_alarm.SchedulePeriodic(
          &btif_a2dp_source_thread,
          base::BindRepeating(&btif_a2dp_source_audio_handle_timer),
          std::chrono::milliseconds(
                  btif_a2dp_source_cb.encoder_interface->get_encoder_interval_ms()));
}

static void btif_a2dp_source_audio_tx_stop_event(void) {
  log::info("is_streaming={} state={}", btif_a2dp_source_is_streaming(),
            btif_a2dp_source_cb.StateStr());

  btif_a2dp_source_cb.stats.session_end_us = bluetooth::common::time_get_os_boottime_us();

  btif_a2dp_source_update_metrics();
  btif_a2dp_source_accumulate_stats(&btif_a2dp_source_cb.stats,
                                    &btif_a2dp_source_cb.accumulated_stats);

  if (btif_av_is_a2dp_offload_running()) {
    return;
  }

  if (!btif_a2dp_source_is_streaming()) {
    return;
  }

  if (!com_android_bluetooth_flags_a2dp_fmq_read_exact()) {
    /* Drain data still left in the queue */
    static constexpr size_t AUDIO_STREAM_OUTPUT_BUFFER_SZ = 28 * 512;
    uint8_t p_buf[AUDIO_STREAM_OUTPUT_BUFFER_SZ * 2];
    bluetooth::audio::a2dp::read(p_buf, sizeof(p_buf));
  }

  /* Stop the timer first */
  btif_a2dp_source_cb.media_alarm.CancelAndWait();
  wakelock_release();

  btif_a2dp_source_cleanup_sharing_slot();

  bluetooth::audio::a2dp::ack_stream_suspended(Status::SUCCESS);

  /* audio engine stopped, reset tx suspended flag */
  btif_a2dp_source_cb.tx_flush = false;

  /* Reset the media feeding state */
  if (btif_a2dp_source_cb.encoder_interface != nullptr) {
    if (btif_a2dp_source_cb.encoder_interface->select_slot != nullptr) {
      btif_a2dp_source_cb.encoder_interface->select_slot(0);
    }
    btif_a2dp_source_cb.encoder_interface->feeding_reset();
  }
}

static void btif_a2dp_source_handle_tx_overflow(size_t frames_n, uint64_t now_us) {
  // Check for TX queue overflow
  // TODO: Using frames_n here is probably wrong: should be "+ 1" instead.
  if (fixed_queue_length(btif_a2dp_source_cb.tx_audio_queue) + frames_n >
      btif_a2dp_source_dynamic_audio_buffer_size) {
    log::warn("TX queue buffer size now={} adding={} max={}",
              (uint32_t)fixed_queue_length(btif_a2dp_source_cb.tx_audio_queue), (uint32_t)frames_n,
              btif_a2dp_source_dynamic_audio_buffer_size);
    // Keep track of drop-outs
    btif_a2dp_source_cb.stats.tx_queue_dropouts++;
    btif_a2dp_source_cb.stats.tx_queue_last_dropouts_us = now_us;

    // Flush all queued buffers on both active and sharing queues so they stay synchronized
    size_t drop_n = fixed_queue_length(btif_a2dp_source_cb.tx_audio_queue);
    btif_a2dp_source_cb.stats.tx_queue_max_dropped_messages =
            std::max(drop_n, btif_a2dp_source_cb.stats.tx_queue_max_dropped_messages);
    int num_dropped_encoded_bytes = 0;
    int num_dropped_encoded_frames = 0;
    while (fixed_queue_length(btif_a2dp_source_cb.tx_audio_queue)) {
      btif_a2dp_source_cb.stats.tx_queue_total_dropped_messages++;
      void* p_data = fixed_queue_try_dequeue(btif_a2dp_source_cb.tx_audio_queue);
      if (p_data != nullptr) {
        auto p_dropped_buf = static_cast<BT_HDR*>(p_data);
        num_dropped_encoded_bytes += p_dropped_buf->len;
        num_dropped_encoded_frames += p_dropped_buf->layer_specific;
        osi_free(p_data);
      }
    }
    if (btif_a2dp_source_cb.tx_sharing_audio_queue != nullptr) {
      fixed_queue_flush(btif_a2dp_source_cb.tx_sharing_audio_queue, osi_free);
    }
    bluetooth::metrics::LogMetricA2dpAudioOverrunEvent(
            btif_av_source_active_peer(), btif_a2dp_source_cb.encoder_interval_ms, drop_n,
            num_dropped_encoded_frames, num_dropped_encoded_bytes);
  }
}

static void btif_a2dp_source_commit_dual_tick(void) {
  auto free_staged = []() {
    for (auto& pkt : s_sharing_tick.pass0_packets) {
      osi_free(pkt.p_buf);
    }
    for (auto* p_buf : s_sharing_tick.pass1_packets) {
      osi_free(p_buf);
    }
    s_sharing_tick.pass0_packets.clear();
    s_sharing_tick.pass1_packets.clear();
  };

  uint64_t now_us = bluetooth::common::time_get_os_boottime_us();
  if (btif_a2dp_source_cb.tx_flush || btif_a2dp_source_cb.tx_audio_queue == nullptr) {
    if (btif_a2dp_source_cb.tx_audio_queue != nullptr) {
      btif_a2dp_source_cb.stats.tx_queue_total_flushed_messages +=
              fixed_queue_length(btif_a2dp_source_cb.tx_audio_queue);
      btif_a2dp_source_cb.stats.tx_queue_last_flushed_us = now_us;
      fixed_queue_flush(btif_a2dp_source_cb.tx_audio_queue, osi_free);
    }
    if (btif_a2dp_source_cb.tx_sharing_audio_queue != nullptr) {
      fixed_queue_flush(btif_a2dp_source_cb.tx_sharing_audio_queue, osi_free);
    }
    free_staged();
    return;
  }

  const size_t n0 = s_sharing_tick.pass0_packets.size();
  const size_t n1 = s_sharing_tick.pass1_packets.size();

  // Keep tx_sharing_audio_queue <= tx_audio_queue: if Pass 1 emitted more packets than Pass 0
  // (e.g., LDAC internal frame accumulator phase difference), drop the oldest excess Pass 1
  // packets so stale buffers never accumulate.
  size_t p1_start = 0;
  if (n1 > n0) {
    p1_start = n1 - n0;
    for (size_t i = 0; i < p1_start; i++) {
      osi_free(s_sharing_tick.pass1_packets[i]);
    }
  }
  const size_t p1_avail = n1 - p1_start;

  for (size_t i = 0; i < n0; i++) {
    StagedEncodedPacket& pkt = s_sharing_tick.pass0_packets[i];
    BT_HDR* p_sharing = (i < p1_avail) ? s_sharing_tick.pass1_packets[p1_start + i] : nullptr;

    btif_a2dp_source_handle_tx_overflow(pkt.frames_n, now_us);

    // Enqueue the sharing packet BEFORE its paired active packet so bta_av_dup_audio_buf
    // is guaranteed to find it ready the moment the main thread dequeues pkt.p_buf.
    if (p_sharing != nullptr && btif_a2dp_source_cb.tx_sharing_audio_queue != nullptr) {
      while (fixed_queue_length(btif_a2dp_source_cb.tx_sharing_audio_queue) >=
             btif_a2dp_source_dynamic_audio_buffer_size) {
        void* p_old = fixed_queue_try_dequeue(btif_a2dp_source_cb.tx_sharing_audio_queue);
        if (p_old != nullptr) {
          osi_free(p_old);
        }
      }
      fixed_queue_enqueue(btif_a2dp_source_cb.tx_sharing_audio_queue, p_sharing);
    } else if (p_sharing != nullptr) {
      osi_free(p_sharing);
    }

    btif_a2dp_source_cb.stats.tx_queue_total_frames += pkt.frames_n;
    btif_a2dp_source_cb.stats.tx_queue_max_frames_per_packet =
            std::max(pkt.frames_n, btif_a2dp_source_cb.stats.tx_queue_max_frames_per_packet);
    fixed_queue_enqueue(btif_a2dp_source_cb.tx_audio_queue, pkt.p_buf);
  }

  s_sharing_tick.pass0_packets.clear();
  s_sharing_tick.pass1_packets.clear();
}

/// Periodic task responsible for encoding the audio stream and forwarding
/// to the remote device. It will read PCM samples from the HAL provided FMQ,
/// encode them into audio frames. Runs on the source worker thread.
///
/// The timer driving the periodic task is cancelled before any state cleanup
/// when the stream is ended.
static void btif_a2dp_source_audio_handle_timer(void) {
  uint64_t timestamp_us = bluetooth::common::time_get_audio_server_tick_us();
  uint64_t stats_timestamp_us = bluetooth::common::time_get_os_boottime_us();
  size_t tx_queue_len = fixed_queue_length(btif_a2dp_source_cb.tx_audio_queue);

  {
    static uint64_t previous_timestamp_us = 0;
    log::verbose("timestamp_us={} delta_us={:08} tx_queue_len={}", timestamp_us,
                 timestamp_us - previous_timestamp_us, tx_queue_len);
    previous_timestamp_us = timestamp_us;
  }

  const tA2DP_ENCODER_INTERFACE* encoder = btif_a2dp_source_cb.encoder_interface;
  log::assert_that(encoder != nullptr,
                   "assert failed: btif_a2dp_source_cb.encoder_interface != nullptr");

#ifdef __ANDROID__
  ATRACE_INT("btif TX queue", tx_queue_len);
#endif

  const bool sharing_active = btif_a2dp_sharing_is_active();

  // Sharing: the reported delay counts the lip sync hold, so a new hold (DeviceSettings mode or
  // slider, a new delay report) goes to the audio HAL now rather than at the next share
  if (sharing_active && btif_a2dp_sharing_update_hold()) {
    do_in_main_thread(base::BindOnce([]() {
      bluetooth::audio::a2dp::set_remote_delay(btif_av_get_audio_delay(A2dpType::kSource));
    }));
  }

  // Per-headset Left/Right bud mute + Mono downmix mode during AudioShare.
  int active_mode = A2DP_SHARING_CH_STEREO;
  int sharing_mode = A2DP_SHARING_CH_STEREO;
  if (sharing_active) {
    active_mode = btif_a2dp_sharing_get_channel_mode(btif_av_source_active_peer());
    sharing_mode = btif_a2dp_sharing_get_channel_mode(btif_a2dp_sharing_get_sharing_peer());
  }

  bool need_dual_encode =
          sharing_active && (active_mode != sharing_mode) && (encoder->select_slot != nullptr);

  if (need_dual_encode) {
    if (!btif_a2dp_source_cb.sharing_slot_initialized) {
      A2dpCodecConfig* a2dp_codec_config = bta_av_get_a2dp_current_codec();
      if (a2dp_codec_config != nullptr) {
        log::info("sharing: initializing slot 1 encoder (active_mode={}, sharing_mode={})",
                  active_mode, sharing_mode);
        encoder->select_slot(1);
        encoder->encoder_init(&btif_a2dp_source_cb.encoder_peer_params, a2dp_codec_config,
                              btif_a2dp_source_read_callback, btif_a2dp_source_enqueue_callback);
        encoder->select_slot(0);
        btif_a2dp_source_cb.sharing_slot_initialized = true;
        btif_a2dp_source_cb.sharing_slot_needs_flush.store(false);
        if (btif_a2dp_source_cb.tx_sharing_audio_queue != nullptr) {
          fixed_queue_flush(btif_a2dp_source_cb.tx_sharing_audio_queue, osi_free);
        }
      } else {
        need_dual_encode = false;
      }
    } else if (btif_a2dp_source_cb.sharing_slot_needs_flush.exchange(false)) {
      encoder->select_slot(1);
      encoder->feeding_flush();
      encoder->select_slot(0);
    }
  } else if (btif_a2dp_source_cb.sharing_slot_initialized) {
    log::info(
            "sharing: cleaning up slot 1 encoder (sharing_active={}, active_mode={}, "
            "sharing_mode={})",
            sharing_active, active_mode, sharing_mode);
    btif_a2dp_source_cleanup_sharing_slot();
  }

  if (encoder->set_transmit_queue_length != nullptr) {
    size_t congestion = tx_queue_len;
    // Sharing: the second sink's queue is downstream of tx_audio_queue, so a packet dropped for
    // either sink since the last tick is reported as a full queue
    if (sharing_active) {
      static uint32_t last_drop_count = 0;
      uint32_t drop_count = bta_av_sharing_drop_count();
      if (drop_count != last_drop_count) {
        last_drop_count = drop_count;
        congestion = std::max<size_t>(congestion, MAX_OUTPUT_A2DP_FRAME_QUEUE_SZ);
      }
    }
    if (encoder->select_slot != nullptr) {
      encoder->select_slot(0);
    }
    encoder->set_transmit_queue_length(congestion);
    if (need_dual_encode) {
      encoder->select_slot(1);
      encoder->set_transmit_queue_length(congestion);
      encoder->select_slot(0);
    }
  }

  s_sharing_tick.ResetForTick(need_dual_encode, active_mode, sharing_mode);

  if (encoder->select_slot != nullptr) {
    encoder->select_slot(0);
  }
  encoder->send_frames(timestamp_us);

  if (need_dual_encode) {
    s_sharing_tick.pass = 1;
    encoder->select_slot(1);
    encoder->send_frames(timestamp_us);
    encoder->select_slot(0);
    s_sharing_tick.pass = 0;
    btif_a2dp_source_commit_dual_tick();
  }

  bta_av_ci_src_data_ready(BTA_AV_CHNL_AUDIO);
  update_scheduling_stats(&btif_a2dp_source_cb.stats.tx_queue_enqueue_stats, stats_timestamp_us,
                          btif_a2dp_source_cb.encoder_interval_ms * 1000);
}

/// Callback invoked by the encoder for reading PCM audio data from the
/// Bluetooth Audio HAL. Runs on the source worker thread.
static uint32_t btif_a2dp_source_read_callback(uint8_t* p_buf, uint32_t len) {
  if (!btif_a2dp_source_cb.sw_audio_is_encoding) {
    return 0;
  }

  // Pass 1 (sharing sink): replay the exact raw Stereo PCM bytes captured in Pass 0 and apply
  // sharing_mode in-place.
  if (s_sharing_tick.dual_pass && s_sharing_tick.pass == 1) {
    if (s_sharing_tick.replay_read_idx >= s_sharing_tick.read_sizes.size()) {
      return 0;
    }
    uint32_t recorded = s_sharing_tick.read_sizes[s_sharing_tick.replay_read_idx++];
    size_t available = s_sharing_tick.raw_pcm.size() - s_sharing_tick.replay_pcm_offset;
    uint32_t to_copy =
            std::min<uint32_t>(len, static_cast<uint32_t>(std::min<size_t>(recorded, available)));
    if (to_copy > 0) {
      std::memcpy(p_buf, s_sharing_tick.raw_pcm.data() + s_sharing_tick.replay_pcm_offset, to_copy);
      apply_channel_mode_pcm(p_buf, to_copy, btif_a2dp_source_cb.pcm_bits_per_sample,
                             btif_a2dp_source_cb.pcm_channel_count, s_sharing_tick.sharing_mode);
    }
    s_sharing_tick.replay_pcm_offset += std::min<size_t>(recorded, available);
    return to_copy;
  }

  uint32_t bytes_read = bluetooth::audio::a2dp::read(p_buf, len);
  log::verbose("wanted={} read={}", len, bytes_read);

  if (bytes_read < len) {
    log::warn("UNDERFLOW: ONLY READ {} BYTES OUT OF {}", bytes_read, len);
    btif_a2dp_source_cb.stats.media_read_total_underflow_bytes += (len - bytes_read);
    btif_a2dp_source_cb.stats.media_read_total_underflow_count++;
    btif_a2dp_source_cb.stats.media_read_last_underflow_us =
            bluetooth::common::time_get_os_boottime_us();
  }

  if (s_sharing_tick.dual_pass) {
    s_sharing_tick.read_sizes.push_back(bytes_read);
    if (bytes_read > 0) {
      s_sharing_tick.raw_pcm.insert(s_sharing_tick.raw_pcm.end(), p_buf, p_buf + bytes_read);
    }
  }

  if (bytes_read > 0 && s_sharing_tick.active_mode != A2DP_SHARING_CH_STEREO) {
    apply_channel_mode_pcm(p_buf, bytes_read, btif_a2dp_source_cb.pcm_bits_per_sample,
                           btif_a2dp_source_cb.pcm_channel_count, s_sharing_tick.active_mode);
  }

  return bytes_read;
}

/// Callback invoked by the encoder for sending encoded audio frames to the
/// remote Bluetooth device. Runs on the source worker thread.
static bool btif_a2dp_source_enqueue_callback(BT_HDR* p_buf, size_t frames_n,
                                              uint32_t /*bytes_read*/) {
  if (s_sharing_tick.dual_pass) {
    if (btif_a2dp_source_cb.tx_flush) {
      log::verbose("tx suspended, discarded dual-pass frame");
      osi_free(p_buf);
      return false;
    }
    if (s_sharing_tick.pass == 0) {
      s_sharing_tick.pass0_packets.push_back({p_buf, frames_n});
    } else {
      s_sharing_tick.pass1_packets.push_back(p_buf);
    }
    return true;
  }

  uint64_t now_us = bluetooth::common::time_get_os_boottime_us();

  // Check if the transmission queue has been flushed.
  if (btif_a2dp_source_cb.tx_flush) {
    log::verbose("tx suspended, discarded frame");

    btif_a2dp_source_cb.stats.tx_queue_total_flushed_messages +=
            fixed_queue_length(btif_a2dp_source_cb.tx_audio_queue);
    btif_a2dp_source_cb.stats.tx_queue_last_flushed_us = now_us;
    fixed_queue_flush(btif_a2dp_source_cb.tx_audio_queue, osi_free);
    if (btif_a2dp_source_cb.tx_sharing_audio_queue != nullptr) {
      fixed_queue_flush(btif_a2dp_source_cb.tx_sharing_audio_queue, osi_free);
    }

    osi_free(p_buf);
    return false;
  }

  btif_a2dp_source_handle_tx_overflow(frames_n, now_us);

  // Update the statistics.
  btif_a2dp_source_cb.stats.tx_queue_total_frames += frames_n;
  btif_a2dp_source_cb.stats.tx_queue_max_frames_per_packet =
          std::max(frames_n, btif_a2dp_source_cb.stats.tx_queue_max_frames_per_packet);

  fixed_queue_enqueue(btif_a2dp_source_cb.tx_audio_queue, p_buf);

  return true;
}

static void btif_a2dp_source_audio_tx_flush_event(void) {
  /* Flush all enqueued audio buffers (encoded) */
  log::info("state={}", btif_a2dp_source_cb.StateStr());

  if (btif_av_is_a2dp_offload_running()) {
    return;
  }

  if (btif_a2dp_source_cb.encoder_interface != nullptr) {
    btif_a2dp_source_cb.encoder_interface->feeding_flush();
    if (btif_a2dp_source_cb.sharing_slot_initialized) {
      btif_a2dp_source_cb.sharing_slot_needs_flush.store(true);
    }
  }

  btif_a2dp_source_cb.stats.tx_queue_total_flushed_messages +=
          fixed_queue_length(btif_a2dp_source_cb.tx_audio_queue);
  btif_a2dp_source_cb.stats.tx_queue_last_flushed_us = bluetooth::common::time_get_os_boottime_us();
  fixed_queue_flush(btif_a2dp_source_cb.tx_audio_queue, osi_free);
  if (btif_a2dp_source_cb.tx_sharing_audio_queue != nullptr) {
    fixed_queue_flush(btif_a2dp_source_cb.tx_sharing_audio_queue, osi_free);
  }
}

static bool btif_a2dp_source_audio_tx_flush_req(void) {
  log::info("state={}", btif_a2dp_source_cb.StateStr());

  do_in_main_thread(base::BindOnce(&btif_a2dp_source_audio_tx_flush_event));
  return true;
}

BT_HDR* btif_a2dp_source_audio_readbuf(void) {
  uint64_t now_us = bluetooth::common::time_get_os_boottime_us();
  BT_HDR* p_buf = (BT_HDR*)fixed_queue_try_dequeue(btif_a2dp_source_cb.tx_audio_queue);

  btif_a2dp_source_cb.stats.tx_queue_total_readbuf_calls++;
  btif_a2dp_source_cb.stats.tx_queue_last_readbuf_us = now_us;
  if (p_buf != nullptr) {
    // Update the statistics
    update_scheduling_stats(&btif_a2dp_source_cb.stats.tx_queue_dequeue_stats, now_us,
                            btif_a2dp_source_cb.encoder_interval_ms * 1000);
  }

  return p_buf;
}

BT_HDR* btif_a2dp_source_sharing_audio_readbuf(void) {
  if (btif_a2dp_source_cb.tx_sharing_audio_queue == nullptr) {
    return nullptr;
  }
  return (BT_HDR*)fixed_queue_try_dequeue(btif_a2dp_source_cb.tx_sharing_audio_queue);
}

static void update_scheduling_stats(SchedulingStats* stats, uint64_t now_us,
                                    uint64_t expected_delta) {
  uint64_t last_us = stats->last_update_us;

  stats->total_updates++;
  stats->last_update_us = now_us;

  if (last_us == 0) {
    return;  // First update: expected delta doesn't apply
  }

  uint64_t deadline_us = last_us + expected_delta;
  if (deadline_us < now_us) {
    // Overdue scheduling
    uint64_t delta_us = now_us - deadline_us;
    // Ignore extreme outliers
    if (delta_us < 10 * expected_delta) {
      stats->max_overdue_scheduling_delta_us =
              std::max(delta_us, stats->max_overdue_scheduling_delta_us);
      stats->total_overdue_scheduling_delta_us += delta_us;
      stats->overdue_scheduling_count++;
      stats->total_scheduling_time_us += now_us - last_us;
    }
  } else if (deadline_us > now_us) {
    // Premature scheduling
    uint64_t delta_us = deadline_us - now_us;
    // Ignore extreme outliers
    if (delta_us < 10 * expected_delta) {
      stats->max_premature_scheduling_delta_us =
              std::max(delta_us, stats->max_premature_scheduling_delta_us);
      stats->total_premature_scheduling_delta_us += delta_us;
      stats->premature_scheduling_count++;
      stats->total_scheduling_time_us += now_us - last_us;
    }
  } else {
    // On-time scheduling
    stats->exact_scheduling_count++;
    stats->total_scheduling_time_us += now_us - last_us;
  }
}

void btif_a2dp_source_debug_dump(int fd) {
  btif_a2dp_source_accumulate_stats(&btif_a2dp_source_cb.stats,
                                    &btif_a2dp_source_cb.accumulated_stats);
  uint64_t now_us = bluetooth::common::time_get_os_boottime_us();
  BtifMediaStats* accumulated_stats = &btif_a2dp_source_cb.accumulated_stats;
  SchedulingStats* enqueue_stats = &accumulated_stats->tx_queue_enqueue_stats;
  SchedulingStats* dequeue_stats = &accumulated_stats->tx_queue_dequeue_stats;
  size_t ave_size;
  uint64_t ave_time_us;

  dprintf(fd, "\nA2DP State:\n");
  dprintf(fd, "  TxQueue:\n");

  dprintf(fd, "  Counts (enqueue/dequeue/readbuf)                        : %zu / %zu / %zu\n",
          enqueue_stats->total_updates, dequeue_stats->total_updates,
          accumulated_stats->tx_queue_total_readbuf_calls);

  dprintf(fd, "  Last update time ago in ms (enqueue/dequeue/readbuf)    : %llu / %llu / %llu\n",
          (enqueue_stats->last_update_us > 0)
                  ? (unsigned long long)(now_us - enqueue_stats->last_update_us) / 1000
                  : 0,
          (dequeue_stats->last_update_us > 0)
                  ? (unsigned long long)(now_us - dequeue_stats->last_update_us) / 1000
                  : 0,
          (accumulated_stats->tx_queue_last_readbuf_us > 0)
                  ? (unsigned long long)(now_us - accumulated_stats->tx_queue_last_readbuf_us) /
                            1000
                  : 0);

  ave_size = 0;
  if (enqueue_stats->total_updates != 0) {
    ave_size = accumulated_stats->tx_queue_total_frames / enqueue_stats->total_updates;
  }
  dprintf(fd, "  Frames per packet (total/max/ave)                       : %zu / %zu / %zu\n",
          accumulated_stats->tx_queue_total_frames,
          accumulated_stats->tx_queue_max_frames_per_packet, ave_size);

  dprintf(fd, "  Counts (flushed/dropped/dropouts)                       : %zu / %zu / %zu\n",
          accumulated_stats->tx_queue_total_flushed_messages,
          accumulated_stats->tx_queue_total_dropped_messages, accumulated_stats->tx_queue_dropouts);

  dprintf(fd, "  Counts (max dropped)                                    : %zu\n",
          accumulated_stats->tx_queue_max_dropped_messages);

  dprintf(fd, "  Last update time ago in ms (flushed/dropped)            : %llu / %llu\n",
          (accumulated_stats->tx_queue_last_flushed_us > 0)
                  ? (unsigned long long)(now_us - accumulated_stats->tx_queue_last_flushed_us) /
                            1000
                  : 0,
          (accumulated_stats->tx_queue_last_dropouts_us > 0)
                  ? (unsigned long long)(now_us - accumulated_stats->tx_queue_last_dropouts_us) /
                            1000
                  : 0);

  dprintf(fd, "  Counts (underflow)                                      : %zu\n",
          accumulated_stats->media_read_total_underflow_count);

  dprintf(fd, "  Bytes (underflow)                                       : %zu\n",
          accumulated_stats->media_read_total_underflow_bytes);

  dprintf(fd, "  Last update time ago in ms (underflow)                  : %llu\n",
          (accumulated_stats->media_read_last_underflow_us > 0)
                  ? (unsigned long long)(now_us - accumulated_stats->media_read_last_underflow_us) /
                            1000
                  : 0);

  //
  // TxQueue enqueue stats
  //
  dprintf(fd, "  Enqueue deviation counts (overdue/premature)            : %zu / %zu\n",
          enqueue_stats->overdue_scheduling_count, enqueue_stats->premature_scheduling_count);

  ave_time_us = 0;
  if (enqueue_stats->overdue_scheduling_count != 0) {
    ave_time_us = enqueue_stats->total_overdue_scheduling_delta_us /
                  enqueue_stats->overdue_scheduling_count;
  }
  dprintf(fd, "  Enqueue overdue scheduling time in ms (total/max/ave)   : %llu / %llu / %llu\n",
          (unsigned long long)enqueue_stats->total_overdue_scheduling_delta_us / 1000,
          (unsigned long long)enqueue_stats->max_overdue_scheduling_delta_us / 1000,
          (unsigned long long)ave_time_us / 1000);

  ave_time_us = 0;
  if (enqueue_stats->premature_scheduling_count != 0) {
    ave_time_us = enqueue_stats->total_premature_scheduling_delta_us /
                  enqueue_stats->premature_scheduling_count;
  }
  dprintf(fd, "  Enqueue premature scheduling time in ms (total/max/ave) : %llu / %llu / %llu\n",
          (unsigned long long)enqueue_stats->total_premature_scheduling_delta_us / 1000,
          (unsigned long long)enqueue_stats->max_premature_scheduling_delta_us / 1000,
          (unsigned long long)ave_time_us / 1000);

  //
  // TxQueue dequeue stats
  //
  dprintf(fd, "  Dequeue deviation counts (overdue/premature)            : %zu / %zu\n",
          dequeue_stats->overdue_scheduling_count, dequeue_stats->premature_scheduling_count);

  ave_time_us = 0;
  if (dequeue_stats->overdue_scheduling_count != 0) {
    ave_time_us = dequeue_stats->total_overdue_scheduling_delta_us /
                  dequeue_stats->overdue_scheduling_count;
  }
  dprintf(fd, "  Dequeue overdue scheduling time in ms (total/max/ave)   : %llu / %llu / %llu\n",
          (unsigned long long)dequeue_stats->total_overdue_scheduling_delta_us / 1000,
          (unsigned long long)dequeue_stats->max_overdue_scheduling_delta_us / 1000,
          (unsigned long long)ave_time_us / 1000);

  ave_time_us = 0;
  if (dequeue_stats->premature_scheduling_count != 0) {
    ave_time_us = dequeue_stats->total_premature_scheduling_delta_us /
                  dequeue_stats->premature_scheduling_count;
  }
  dprintf(fd, "  Dequeue premature scheduling time in ms (total/max/ave) : %llu / %llu / %llu\n",
          (unsigned long long)dequeue_stats->total_premature_scheduling_delta_us / 1000,
          (unsigned long long)dequeue_stats->max_premature_scheduling_delta_us / 1000,
          (unsigned long long)ave_time_us / 1000);
}

static void btif_a2dp_source_update_metrics(void) {
  BtifMediaStats stats = btif_a2dp_source_cb.stats;
  SchedulingStats enqueue_stats = stats.tx_queue_enqueue_stats;

  bluetooth::metrics::A2dpSession metrics;
  metrics.codec_index = stats.codec_index;
  metrics.is_a2dp_offload = btif_av_is_a2dp_offload_running();

  // session_start_us is 0 when btif_a2dp_source_start_audio_req() is not called
  // mark the metric duration as invalid (-1) in this case
  if (stats.session_start_us != 0) {
    metrics.audio_duration_ms = (stats.session_end_us - stats.session_start_us) / 1000;
  }

  if (enqueue_stats.total_updates > 1) {
    metrics.media_timer_min_ms = btif_a2dp_source_cb.encoder_interval_ms -
                                 (enqueue_stats.max_premature_scheduling_delta_us / 1000);
    metrics.media_timer_max_ms = btif_a2dp_source_cb.encoder_interval_ms +
                                 (enqueue_stats.max_overdue_scheduling_delta_us / 1000);

    metrics.total_scheduling_count = enqueue_stats.overdue_scheduling_count +
                                     enqueue_stats.premature_scheduling_count +
                                     enqueue_stats.exact_scheduling_count;
    if (metrics.total_scheduling_count > 0) {
      metrics.media_timer_avg_ms =
              enqueue_stats.total_scheduling_time_us / (1000 * metrics.total_scheduling_count);
    }

    metrics.buffer_overruns_max_count = stats.tx_queue_max_dropped_messages;
    metrics.buffer_overruns_total = stats.tx_queue_total_dropped_messages;
    metrics.buffer_underruns_count = stats.media_read_total_underflow_count;
    metrics.buffer_underruns_average = 0;
    if (metrics.buffer_underruns_count > 0) {
      metrics.buffer_underruns_average =
              (float)stats.media_read_total_underflow_bytes / metrics.buffer_underruns_count;
    }
  }

  if (metrics.audio_duration_ms != -1) {
    bluetooth::metrics::LogA2dpSessionReported(btif_av_source_active_peer(), metrics);
  }
}

void btif_a2dp_source_set_dynamic_audio_buffer_size(uint8_t dynamic_audio_buffer_size) {
  btif_a2dp_source_dynamic_audio_buffer_size = dynamic_audio_buffer_size;
}
