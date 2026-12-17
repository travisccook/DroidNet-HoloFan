// Brownout ride-through (HoloFan 0.9.30): the ESP-IDF side of
// lib/FanLogic/BrownoutRide.h. bodStart() replaces ESP-IDF's brownout
// interrupt, whose handler restarts the chip at every dip under 2.51 V, with
// one that hands the dip to a guard task. The detector stays at the same
// level (CONFIG_ESP_BROWNOUT_DET_LVL), raises no hardware reset (as before:
// ESP-IDF's own handler did the restart), and no longer closes the flash or
// powers the RF down at a dip, except that the flash close is on while the
// flash is being written. A dip during a flash write restarts at once, as
// ESP-IDF did; any other dip is measured and ridden out, or ends in a clean
// restart when it lasts or repeats (BrownoutRide.h). docs/HOW_IT_WORKS.md
// section 7 has the whole story.
#ifndef FAN_BOD_GUARD_H
#define FAN_BOD_GUARD_H
#include <stdint.h>

struct BodHooks {
  bool (*canReport)() = nullptr;              // a "[fan] brownout ridden" line can go out now
  void (*report)(const char* line) = nullptr; // send it (the console mirror goes to RTERM)
  bool (*inMaint)() = nullptr;                // the fan is in maintenance mode
  void (*beforeRestart)(uint8_t why) = nullptr;   // fanlogic::BodWhy, right before esp_restart()
};

// Early in app_main, before the first flash write. False: the interrupt
// could not be taken, and ESP-IDF's own brownout handling (a restart at every
// dip) is back.
bool bodStart();
void bodSetHooks(const BodHooks& hooks);
// The ride-through is in place (bodStart succeeded).
bool bodActive();
// Within a dip or BOD_HOLD_MS after one: the radio should transmit low.
bool bodHolding();
// Wait, at most maxMs, until the hold is over. For a task that may block;
// returns at once anywhere else. True if it waited.
bool bodWaitQuiet(uint32_t maxMs);
// #HLFQ's bod=<ridden>/<longest ms>.
uint32_t bodRidden();
uint32_t bodLongestMs();
// #HLFE/#HLFJ take the detector (SagMeter.cpp): bodPause() before they move
// the threshold, bodResume() after they put it back to the configured level.
void bodPause();
void bodResume();

#endif
