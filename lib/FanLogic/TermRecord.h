// A restart the fan reports by itself (HoloFan 0.9.21). The fan otherwise
// speaks on RTERM only after a command, so a reset (a brownout when the Wi-Fi
// goes to full power, a crash) left it back on the mesh in silence. The WCB
// that last commanded the fan, and whether the fan was in maintenance or
// restarting on purpose, live in .noinit RAM, which survives every reset but
// a real power-up; magic and CRC reject what a power-up leaves there. The
// next boot tells that WCB "[fan] restarted (rst=N)".
// Header-only.
#ifndef FANLOGIC_TERM_RECORD_H
#define FANLOGIC_TERM_RECORD_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "Crc32.h"

namespace fanlogic {

constexpr uint32_t TERM_RECORD_MAGIC = 0x5445524Du;   // "TERM"
constexpr uint8_t TERM_TARGET_MAX = 20;               // node ids 1..20 (wcb::MAX_ID)

struct TermRecord {
  uint32_t magic;
  uint8_t  target;       // the WCB (node id) that last sent the fan an #HLF/#HLZ command
  uint8_t  maint;        // 1: in maintenance (left the mesh to join Wi-Fi)
  uint8_t  planned;      // 1: the fan restarted itself (the reboot of an OTA, a console restart)
  uint8_t  why;          // 0.9.30: 1 brownout too long, 2 brownout storm (BodWhy); was padding, 0
                         // in a record written by 0.9.29 or older
  uint32_t check;
};

inline uint32_t termRecordCheck(const TermRecord& r) { return crc32Update(0, &r, offsetof(TermRecord, check)); }

inline void termRecordSeal(TermRecord& r) {
  r.magic = TERM_RECORD_MAGIC;
  r.check = termRecordCheck(r);
}

inline bool termRecordValid(const TermRecord& r) {
  return r.magic == TERM_RECORD_MAGIC && r.target >= 1 && r.target <= TERM_TARGET_MAX && r.check == termRecordCheck(r);
}

// A command from `target`. On a record that was not valid (the first command
// after a power-up) the flags start cleared. False, and no change, for a
// target outside 1..20.
inline bool termRecordSet(TermRecord& r, uint8_t target) {
  if (target < 1 || target > TERM_TARGET_MAX) return false;
  if (!termRecordValid(r)) r = TermRecord{};
  r.target = target;
  termRecordSeal(r);
  return true;
}

// Leaving the mesh for maintenance (on), back on the mesh (off). Nothing to
// do while no WCB has commanded the fan: a report would have nobody to go to.
inline void termRecordSetMaint(TermRecord& r, bool on) {
  if (!termRecordValid(r)) return;
  r.maint = on ? 1 : 0;
  termRecordSeal(r);
}

// Right before the fan's own esp_restart().
inline void termRecordSetPlanned(TermRecord& r) {
  if (!termRecordValid(r)) return;
  r.planned = 1;
  termRecordSeal(r);
}

// 0.9.30: right before the fan's own restart on a brownout it did not ride
// out (BrownoutRide.h): 1 too long, 2 a storm. Not "planned": the supply
// failed.
inline void termRecordSetBrownout(TermRecord& r, uint8_t why) {
  if (!termRecordValid(r)) return;
  r.why = why;
  termRecordSeal(r);
}

// At boot, with esp_reset_reason(): the line to send the record's target,
//   "[fan] restarted (rst=9)"
//   "[fan] restarted (rst=9), in maintenance"
//   "[fan] restarted (rst=9), brownout too long"            (0.9.30)
//   "[fan] restarted (rst=9), brownout storm, in maintenance" (0.9.30)
//   "[fan] restarted after an OTA or restart (rst=3)"
// Returns its length, 0 when the record is not valid (no line), or -1 when it
// does not fit in `size`. A valid record keeps its target and has its flags
// cleared afterwards: the new boot is on the mesh, and its own restart is
// not planned.
inline int restartReport(TermRecord& r, int rst, char* out, size_t size) {
  if (size > 0) out[0] = '\0';
  if (!termRecordValid(r)) return 0;
  int n;
  if (r.planned) n = snprintf(out, size, "[fan] restarted after an OTA or restart (rst=%d)", rst);
  else
    n = snprintf(out, size, "[fan] restarted (rst=%d)%s%s", rst,
                 r.why == 1 ? ", brownout too long" : r.why == 2 ? ", brownout storm" : "",
                 r.maint ? ", in maintenance" : "");
  r.maint = 0;
  r.planned = 0;
  r.why = 0;
  termRecordSeal(r);
  if (n < 0 || (size_t)n >= size) {
    if (size > 0) out[0] = '\0';
    return -1;
  }
  return n;
}

// The boot line ("[fan] MCU at connect: ..."), with "; rst=N" appended when
// it fits in `size`; otherwise the line as it was. Returns the line's length.
inline int bootLineAddRst(char* line, size_t size, int rst) {
  size_t len = 0;
  while (len < size && line[len]) len++;
  if (len >= size) return -1;                          // not a string in `size`: left alone
  int m = snprintf(line + len, size - len, "; rst=%d", rst);
  if (m < 0 || len + (size_t)m >= size) {
    line[len] = '\0';
    return (int)len;
  }
  return (int)len + m;
}

}  // namespace fanlogic
#endif
