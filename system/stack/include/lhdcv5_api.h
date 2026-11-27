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

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

typedef enum {
  LHDC_SAMPLE_FRAME_2P5MS_96000KHZ = 240,
  LHDC_SAMPLE_FRAME_5MS_44100KHZ = 240,
  LHDC_SAMPLE_FRAME_5MS_48000KHZ = 240,
  LHDC_SAMPLE_FRAME_5MS_96000KHZ = 480,
  LHDC_SAMPLE_FRAME_5MS_192000KHZ = 960,
  LHDC_SAMPLE_FRAME_10MS_44100KHZ = 480,
  LHDC_SAMPLE_FRAME_10MS_48000KHZ = 480,
  LHDC_MAX_SAMPLE_FRAME = 1920,
} LHDC_SAMPLE_FRAME_T;

typedef struct lhdc_cb_t lhdc_cb_t;
typedef int32_t STATUS_LHDC_BT;
typedef struct lhdc_cb_t* HANDLE_LHDC_BT;

#define LHDC_SR_192000HZ 192000
#define LHDC_SR_96000HZ 96000
#define LHDC_SR_48000HZ 48000
#define LHDC_SR_44100HZ 44100

#define LHDCBT_SMPL_FMT_S24 24
#define LHDCBT_SMPL_FMT_S16 16

#define LHDC_ENC_INTERVAL_20MS 20
#define LHDC_ENC_INTERVAL_10MS 10

#define LHDC_QUALITY_CTRL_RESET_ABR 128
#define LHDC_QUALITY_AUTO 13
#define LHDC_QUALITY_MAX_BITRATE 12
#define LHDC_QUALITY_HIGH1 8
#define LHDC_QUALITY_HIGH 7
#define LHDC_QUALITY_MID 6
#define LHDC_QUALITY_LOW 5
#define LHDC_QUALITY_LOW4 4
#define LHDC_QUALITY_LOW3 3
#define LHDC_QUALITY_LOW2 2
#define LHDC_QUALITY_LOW1 1
#define LHDC_QUALITY_LOW0 0

#define LHDC_VERSION_1 1

#define LHDC_FRET_BUF_NOT_ENOUGH -11
#define LHDC_FRET_ERROR -10
#define LHDC_FRET_AR_NOT_READY -9
#define LHDC_FRET_CODEC_NOT_READY -8
#define LHDC_FRET_INVALID_CODEC -7
#define LHDC_FRET_INVALID_HANDLE_AR -6
#define LHDC_FRET_INVALID_HANDLE_CBUF -5
#define LHDC_FRET_INVALID_HANDLE_ENC -4
#define LHDC_FRET_INVALID_HANDLE_PARA -3
#define LHDC_FRET_INVALID_HANDLE_CB -2
#define LHDC_FRET_INVALID_INPUT_PARAM -1
#define LHDC_FRET_SUCCESS 0
