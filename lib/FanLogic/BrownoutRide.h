// Riding out a brownout (HoloFan 0.9.30). The fan's ESP32-C2 shares its
// 3.3 V rail with the LEDs, the MCU and the audio amplifier; loud sound dips
// it under the brownout detector's 2.51 V for a millisecond or two, and up to
// 0.9.29 every such dip restarted the ESP (rst=9), often in the middle of an
// upload. Since 0.9.30 the detector raises an interrupt and these rules
// decide what happens (the glue is firmware/holofan/components/bod_guard):
//
//   a dip               the interrupt starts it; the guard task looks every
//                       ~1 ms whether the detector tripped again
//   ridden              a 1 ms look with no new trip: the dip is over and
//                       counted; nothing restarts
//   RESTART_LONG        still low after BOD_LONG_MS: the supply is failing,
//                       not dipping; restart (esp_restart, reported rst=9)
//   RESTART_STORM       BOD_STORM_DIPS dips, or BOD_STORM_LOW_MS of low time,
//                       within BOD_STORM_WINDOW_MS: restart the same way
//   the hold            from the dip's start until BOD_HOLD_MS after its end:
//                       flash writes wait (at most BOD_DEFER_MAX_MS each) and
//                       the radio transmits at BOD_HOLD_TX_DBM
//
// A dip while the flash is being written is not ridden: the glue restarts at
// once, as ESP-IDF did (docs/HOW_IT_WORKS.md section 7). Pure C++: no ESP-IDF
// headers, so the native env tests it. Times are uptime milliseconds
// (uint32_t, compared modulo 2^32).
#ifndef FANLOGIC_BROWNOUT_RIDE_H
#define FANLOGIC_BROWNOUT_RIDE_H
#include <stddef.h>
#include <stdint.h>
#include "TxPower.h"

namespace fanlogic {

// The longest dip ridden. Audio sags follow the sound wave (a 20 Hz bass
// note dips for at most 25 ms) and a mesh frame is on air for 0.4 ms; 50 ms
// under 2.51 V is no dip but a supply that has dropped, so the fan restarts
// cleanly rather than run on far below its rated minimum.
constexpr uint32_t BOD_LONG_MS = 50;
constexpr uint32_t BOD_STORM_WINDOW_MS = 1000;
constexpr int      BOD_STORM_DIPS = 20;        // dips within the window (volume 3 measured ~1.5 ms low a second)
constexpr uint32_t BOD_STORM_LOW_MS = 200;     // or this much time under the threshold within it
constexpr uint32_t BOD_HOLD_MS = 250;          // after a dip: writes wait, TX power low
constexpr uint32_t BOD_DEFER_MAX_MS = 300;     // a flash write waits at most this long for quiet (the mesh
                                               // task saves too, and must poll within the 500 ms ETM window)
constexpr uint32_t BOD_REPORT_GAP_MS = 10000;  // at most one "[fan] brownout ridden" line per gap
constexpr int      BOD_HOLD_TX_DBM = TX_DBM_MIN;

enum class BodVerdict : uint8_t { IDLE, MEASURING, RIDDEN, RESTART_LONG, RESTART_STORM };

// Why the fan restarted itself on a brownout, kept in TermRecord.why.
enum class BodWhy : uint8_t { NONE = 0, LONG = 1, STORM = 2 };

class BrownoutRide {
 public:
  // The interrupt at `at`; `maint`: the fan is in maintenance mode. A dip
  // already being measured goes on (no second start).
  void dipStart(uint32_t at, bool maint);
  // A ~1 ms look while measuring: `stillLow` = the detector tripped again
  // since the last look. IDLE when no dip is being measured.
  BodVerdict poll(uint32_t now, bool stillLow);
  // The detector was taken away (#HLFE/#HLFJ): the dip ends uncounted.
  void abandon();

  bool measuring() const { return measuring_; }
  // ms until the hold ends; 0 = quiet. BOD_HOLD_MS while a dip is measured.
  uint32_t quietIn(uint32_t now) const;
  BodWhy why(BodVerdict v) const;

  uint32_t ridden() const { return ridden_; }        // dips ridden since boot
  uint32_t longestMs() const { return longest_; }    // the longest of them

  // "[fan] brownout ridden (n=<new>, ms=<longest new>, total=<ridden>)",
  // ", in maintenance" added when one of the new dips came in maintenance.
  // Only when there are new dips, `canSend`, and BOD_REPORT_GAP_MS has
  // passed since the last line. Length, 0 for no line, -1 if it does not fit
  // (the dips stay pending).
  int takeReport(uint32_t now, bool canSend, char* out, size_t size);

 private:
  void storm(uint32_t end, uint32_t ms);
  bool measuring_ = false;
  uint32_t start_ = 0;
  bool startMaint_ = false;
  bool haveEnd_ = false;
  uint32_t end_ = 0;
  uint32_t ridden_ = 0;
  uint32_t longest_ = 0;
  // The last BOD_STORM_DIPS dip ends and lengths, oldest first from head_.
  uint32_t ends_[BOD_STORM_DIPS] = {0};
  uint32_t lens_[BOD_STORM_DIPS] = {0};
  int count_ = 0;
  int head_ = 0;
  // Not yet reported.
  uint32_t newDips_ = 0;
  uint32_t newLongest_ = 0;
  bool newMaint_ = false;
  bool reported_ = false;
  uint32_t reportAt_ = 0;
};

}  // namespace fanlogic
#endif
