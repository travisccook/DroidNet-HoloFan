// When maintenance may start (HoloFan 0.9.21). No maintenance join before
// fan uptime 20 s: a Wi-Fi join at full power right after power-up (the
// start-up clip playing, the power-cycle count still being written) is when
// the fan's ESP32-C2 was seen to restart by itself. A request that comes
// earlier is held and runs at 20 s; the fan stays on the mesh meanwhile and
// answers commands. Header-only.
#ifndef FANLOGIC_MAINT_START_H
#define FANLOGIC_MAINT_START_H
#include <stdint.h>

namespace fanlogic {

constexpr uint32_t MAINT_EARLIEST_MS = 20000;    // fan uptime before which no maintenance join starts
constexpr uint32_t MAINT_NO_CLIENT_MS = 120000;  // a mesh-entered session nobody connects to ends (F3)
constexpr uint32_t MAINT_IDLE_MS = 600000;       // a mesh-entered session with no new connection ends (F3)

// The one held maintenance request of the start-up. Single-task: the mesh
// task requests, and calls take() every loop.
class MaintDefer {
 public:
  // A request to enter maintenance on `profile`, at fan uptime `upMs`, from a
  // WCB on the mesh (fromMesh, `sender` its node id) or from the fan itself
  // (console; pcycle: three short power cycles). True: run it now, and any
  // held request is dropped. False: it is held (dueInS, take), replacing a
  // request held earlier, except a held power-cycle request, which nothing
  // replaces: it is the owner's explicit way back in, and false then means
  // that one is what will run. Start-up ends for good once uptime reaches
  // MAINT_EARLIEST_MS here or in take(), so a 32-bit uptime wrap never holds
  // a request again.
  bool request(uint8_t profile, bool fromMesh, uint8_t sender, bool pcycle, uint32_t upMs) {
    latch(upMs);
    if (held_ && pcycle_) return false;            // a due one too: taken at the next loop, before any other
    if (started_) {
      held_ = false;
      return true;
    }
    held_ = true;
    profile_ = profile;
    fromMesh_ = fromMesh;
    sender_ = sender;
    pcycle_ = pcycle;
    return false;
  }

  bool held() const { return held_; }
  uint8_t heldProfile() const { return profile_; }

  // Call every loop. True once, when a held request is due: its profile,
  // where it came from and its sender. The outputs are left alone otherwise.
  bool take(uint32_t upMs, uint8_t& profile, bool& fromMesh, uint8_t& sender) {
    latch(upMs);
    if (!held_ || !started_) return false;
    held_ = false;
    profile = profile_;
    fromMesh = fromMesh_;
    sender = sender_;
    return true;
  }

  // Whole seconds until a held request runs, rounded up and at least 1, so a
  // requester that moves its deadline by it never moves it too little.
  uint32_t dueInS(uint32_t upMs) const {
    uint32_t left = (!started_ && upMs < MAINT_EARLIEST_MS) ? MAINT_EARLIEST_MS - upMs : 0;
    uint32_t s = (left + 999) / 1000;
    return s < 1 ? 1 : s;
  }

 private:
  void latch(uint32_t upMs) {
    if (upMs >= MAINT_EARLIEST_MS) started_ = true;
  }

  bool started_ = false;     // start-up is over (a one-time latch)
  bool held_ = false;
  bool fromMesh_ = false;
  bool pcycle_ = false;
  uint8_t profile_ = 0;
  uint8_t sender_ = 0;
};

}  // namespace fanlogic
#endif
