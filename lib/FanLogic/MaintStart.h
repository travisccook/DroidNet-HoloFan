// When maintenance may start, and when a session nobody uses ends (HoloFan
// 0.9.21). Header-only.
//
// No maintenance join before fan uptime 20 s: a Wi-Fi join at full power
// right after power-up (the start-up clip playing, the power-cycle count
// still being written) is when the fan's ESP32-C2 was seen to restart by
// itself. A request that comes earlier is held and runs at 20 s; the fan
// stays on the mesh meanwhile and answers commands.
//
// A session a WCB started (#HLZX over the mesh) goes back to the mesh by
// itself when nobody uses it (maintLeave): no client within 120 s of the
// server starting, or no new connection for 10 min. Sessions the fan
// started itself (console, three power cycles) keep no limit.
#ifndef FANLOGIC_MAINT_START_H
#define FANLOGIC_MAINT_START_H
#include <atomic>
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

// Why a mesh-entered session ends by itself (F3); NONE: it does not.
enum class MaintLeave : uint8_t { NONE, NO_CLIENT, IDLE };

// What maintLeave looks at, on the mesh task every loop. Times are the
// fan's 32-bit millisecond uptime.
struct MaintLeaveIn {
  bool serving = false;           // SERVING, and the HTTP server started
  bool fromMesh = false;          // a WCB started the session (#HLZX from another node)
  bool uploadActive = false;      // a resumable upload session is running
  bool requestBusy = false;       // a request body is being received (OTA, clip PUT)
  uint32_t opensSinceServe = 0;   // TCP connections the server accepted since it started
  uint32_t servingSince = 0;      // when the server started
  uint32_t lastOpen = 0;          // the last accepted connection (read only when opensSinceServe > 0)
  uint32_t lastBusy = 0;          // the last loop that saw uploadActive or requestBusy (servingSince if none)
  uint32_t now = 0;
};

// A session that nobody uses goes back to the mesh: only one a WCB started,
// only while serving, never while an upload or a request body runs.
// NO_CLIENT: nothing connected within MAINT_NO_CLIENT_MS of the start.
// IDLE: something connected, then no new connection for MAINT_IDLE_MS,
// counted from the end of the last upload or request body if that is later
// (an upload's chunks may all come over one kept-alive connection).
// Unsigned differences throughout: right across the uptime wrap.
inline MaintLeave maintLeave(const MaintLeaveIn& in) {
  if (!in.serving || !in.fromMesh || in.uploadActive || in.requestBusy) return MaintLeave::NONE;
  if (in.opensSinceServe == 0)
    return (uint32_t)(in.now - in.servingSince) >= MAINT_NO_CLIENT_MS ? MaintLeave::NO_CLIENT : MaintLeave::NONE;
  if ((uint32_t)(in.now - in.lastOpen) >= MAINT_IDLE_MS && (uint32_t)(in.now - in.lastBusy) >= MAINT_IDLE_MS)
    return MaintLeave::IDLE;
  return MaintLeave::NONE;
}

// The fan's line when maintenance ends. DroidNet reads any line containing
// "returning to mesh": keep these texts exactly as they are.
static_assert(MAINT_NO_CLIENT_MS == 120000 && MAINT_IDLE_MS == 600000, "maintReturnLine's texts name these limits");
inline const char* maintReturnLine(MaintLeave why) {
  switch (why) {
    case MaintLeave::NO_CLIENT: return "[maint] returning to mesh (no client came within 120 s)";
    case MaintLeave::IDLE: return "[maint] returning to mesh (no request for 10 min)";
    default: return "[maint] returning to mesh";
  }
}

// The card reread a clip lease owes (0.9.28). It waits for the return to the
// mesh: run right after an upload (two play reads, then up to LIST_READS
// listings of the card), it held the MCU link past the 5 s DroidNet gives
// GET /api/clips, the request every Sync makes next. Owed once, however
// many uploads and deletes a session made. Set by the HTTP task, taken by
// the mesh task.
class LeaseReread {
 public:
  void leaseEnded(bool changed) { if (changed) owed_.store(true); }
  bool takeAtReturn() { return owed_.exchange(false); }

 private:
  std::atomic<bool> owed_{false};
};

}  // namespace fanlogic
#endif
