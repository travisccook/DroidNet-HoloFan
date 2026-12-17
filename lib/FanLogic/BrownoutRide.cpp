#include "BrownoutRide.h"
#include <stdio.h>

namespace fanlogic {

void BrownoutRide::dipStart(uint32_t at, bool maint) {
  if (measuring_) return;
  measuring_ = true;
  start_ = at;
  startMaint_ = maint;
}

void BrownoutRide::abandon() { measuring_ = false; }

BodWhy BrownoutRide::why(BodVerdict v) const {
  if (v == BodVerdict::RESTART_LONG) return BodWhy::LONG;
  if (v == BodVerdict::RESTART_STORM) return BodWhy::STORM;
  return BodWhy::NONE;
}

BodVerdict BrownoutRide::poll(uint32_t now, bool stillLow) {
  if (!measuring_) return BodVerdict::IDLE;
  uint32_t ms = now - start_;
  if (stillLow) return ms >= BOD_LONG_MS ? BodVerdict::RESTART_LONG : BodVerdict::MEASURING;
  if (ms == 0) ms = 1;                                 // the interrupt itself: under 1 ms
  measuring_ = false;
  haveEnd_ = true;
  end_ = now;
  ridden_++;
  if (ms > longest_) longest_ = ms;
  newDips_++;
  if (ms > newLongest_) newLongest_ = ms;
  if (startMaint_) newMaint_ = true;
  storm(now, ms);
  uint32_t low = 0;
  int inWindow = 0;
  for (int i = 0; i < count_; i++) {
    int k = (head_ + i) % BOD_STORM_DIPS;
    if (now - ends_[k] < BOD_STORM_WINDOW_MS) {
      inWindow++;
      low += lens_[k];
    }
  }
  if (inWindow >= BOD_STORM_DIPS || low >= BOD_STORM_LOW_MS) return BodVerdict::RESTART_STORM;
  return BodVerdict::RIDDEN;
}

void BrownoutRide::storm(uint32_t end, uint32_t ms) {
  int k;
  if (count_ < BOD_STORM_DIPS) {
    k = (head_ + count_) % BOD_STORM_DIPS;
    count_++;
  } else {
    k = head_;                                         // overwrite the oldest
    head_ = (head_ + 1) % BOD_STORM_DIPS;
  }
  ends_[k] = end;
  lens_[k] = ms;
}

uint32_t BrownoutRide::quietIn(uint32_t now) const {
  if (measuring_) return BOD_HOLD_MS;
  if (!haveEnd_) return 0;
  uint32_t since = now - end_;
  return since < BOD_HOLD_MS ? BOD_HOLD_MS - since : 0;
}

int BrownoutRide::takeReport(uint32_t now, bool canSend, char* out, size_t size) {
  if (size > 0) out[0] = '\0';
  if (newDips_ == 0 || !canSend) return 0;
  if (reported_ && now - reportAt_ < BOD_REPORT_GAP_MS) return 0;
  int n = snprintf(out, size, "[fan] brownout ridden (n=%lu, ms=%lu, total=%lu)%s", (unsigned long)newDips_,
                   (unsigned long)newLongest_, (unsigned long)ridden_, newMaint_ ? ", in maintenance" : "");
  if (n < 0 || (size_t)n >= size) {
    if (size > 0) out[0] = '\0';
    return -1;
  }
  reported_ = true;
  reportAt_ = now;
  newDips_ = 0;
  newLongest_ = 0;
  newMaint_ = false;
  return n;
}

}  // namespace fanlogic
