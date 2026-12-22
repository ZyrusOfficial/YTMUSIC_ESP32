// Adapted from CHIPTUNE32 (github.com/ZyrusOfficial/CHIPTUNE32) by the same author — reused with permission.
// Small pictures for the screen. One byte per row, the left-most pixel is the highest bit used.
#pragma once
#include <stdint.h>

namespace yt {

static const int ICON_PLAY_W = 7;
static const int ICON_PLAY_H = 7;
static const uint8_t ICON_PLAY[7] = {0x40, 0x70, 0x7C, 0x7F, 0x7C, 0x70, 0x40};

static const int ICON_PAUSE_W = 7;
static const int ICON_PAUSE_H = 7;
static const uint8_t ICON_PAUSE[7] = {0x36, 0x36, 0x36, 0x36, 0x36, 0x36, 0x36};

static const int ICON_NOTE_W = 8;
static const int ICON_NOTE_H = 8;
static const uint8_t ICON_NOTE[8] = {0x3E, 0x22, 0x22, 0x22, 0x66, 0xEE, 0xEE, 0x00};

static const int ICON_CHECK_W = 7;
static const int ICON_CHECK_H = 5;
static const uint8_t ICON_CHECK[5] = {0x01, 0x06, 0x4C, 0x38, 0x10};

static const int ICON_CLOUD_W = 7;
static const int ICON_CLOUD_H = 4;
static const uint8_t ICON_CLOUD[4] = {0x38, 0x46, 0x42, 0x7F};

}  // namespace yt
