#ifndef HOLOFAN_STATUS_H
#define HOLOFAN_STATUS_H
#include <stddef.h>
#include <stdint.h>

// Pure C++ types shared by the HoloFan firmware's command and status layer.
// NO Arduino / ESP-IDF headers here: this library compiles in the native test env.

namespace holofan {

enum class FanState { NOMCU, READY };          // NOMCU: the LED/SD MCU does not answer
enum class Play { UNKNOWN, PLAYING, IDLE };

constexpr size_t CLIP_NAME_MAX = 63;            // longest clip name we read from the listing (bytes, without NUL)

struct Status {
  FanState state = FanState::NOMCU;
  int      fileIndex = 0;        // 1-based position of the clip playing in the card listing, as a listing read found it; 0 = not known / not listed
  char     fileName[25] = {0};   // as reported by PlayInfo, truncated to 24
  Play     play = Play::UNKNOWN;
  int      progress = 0;
  int      total = 0;
  int      brightness = 0;       // 1-3, 0 = unknown
  int      volume = 0;           // 1-3, 0 = unknown
  bool     loopAll = true;       // true = all, false = one
  int8_t   switcher = -1;        // 1 on, 0 off, -1 unknown (the MCU never reports it)
  char     err[16] = "none";     // result of the last action
  uint8_t  listPos = 0;          // clip list position, 1-based over kept entries; 0 = no list playing
  uint8_t  listCount = 0;        // the list's kept entries; 0 = no list playing
};

} // namespace holofan
#endif
