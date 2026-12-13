// The one-list mailbox (HoloFan 0.9.22), shared by the mesh task and the MCU
// task behind one lock (FanMcu's status mutex, passed in as two function
// pointers). Every public method but attach and record takes the lock exactly
// once and calls nothing outside while it holds it.
//
// The mesh task puts a parsed #HLFH request in with a new generation; the MCU
// task's runner takes it into the .noinit list record by that generation and
// commits each change (position, state, report) under the same generation, so
// anything the runner does for a list that has since ended changes nothing.
// A generation ends with every end (cancel, refuse, finish, another list).
//
// Reports wait in a ring of LIST_REPORT_QUEUE records until the mesh task
// sends them. A full ring drops its oldest record, so the newest (an ended)
// is never the one lost. A started whose pool a newer list has taken is
// dropped when it comes up. Both count in dropped().
//
// The record: the runner writes the name pool only between take and the
// commit that carries started; the lines read it under the lock. An end
// clears the record's magic and leaves its bytes, so a started still waiting
// in the ring keeps its skip slots until the next take.
#ifndef FANLOGIC_LIST_MAILBOX_H
#define FANLOGIC_LIST_MAILBOX_H
#include <stdint.h>
#include <type_traits>
#include "ClipList.h"
#include "ListRecord.h"
#include "ListReport.h"

namespace fanlogic {

constexpr int LIST_REPORT_QUEUE = 4, LIST_REPORT_TRIES = 3;

enum class ListState : uint8_t { IDLE, STARTING, PLAYING };   // WAITING for the MCU counts as STARTING
enum class ListPut : uint8_t { NEW, ALREADY, WAITING };
struct ListPutResult { ListPut kind; uint32_t gen; ListReport reply; };   // NEW: reply is the waiting line
struct ListLock { void (*take)(); void (*give)(); };
struct ListProgress { uint8_t cur, next; uint16_t lap, nextLap; uint32_t dueAt; ListState state; };

class ListMailbox {                                               // every member starts at zero
 public:
  // Once, before any task (it does not take the lock, which may not exist
  // yet). A valid record is a list from before an ESP reset: STARTING, taken,
  // generation 1, for the runner's boot table. Anything else is cleared.
  void attach(ListRecord* rec, ListLock lock);

  // --- mesh task
  // #HLFH. The same id while PLAYING: ALREADY, reply "already" to the sender;
  // while STARTING: WAITING, reply "waiting" to the sender; neither changes
  // anything. Otherwise NEW: a running or starting list ends (#HLFH, to its
  // own starter), the request is kept with its sender as the starter and now
  // as its acceptance time, the generation moves on and the state is
  // STARTING; reply is the waiting line, which the mesh sends only while the
  // fan is not READY.
  ListPutResult put(const holofan::ListRequest& req, uint8_t sender, uint32_t now);
  // #HLFI, to the asker: playing (slots: every kept entry's slot, nSlots of
  // them; room for LIST_FAN_MAX), starting, or none with the last start's id
  // and how it ended. next is 0 when the change is due or being sent.
  ListReport answer(uint32_t now, uint8_t asker, uint8_t* slots, int& nSlots) const;
  // #HLFS's list field: the position and kept count while PLAYING, else 0/0.
  void statusField(uint8_t& pos, uint8_t& count) const;
  // The oldest ring record, left in the ring; a started gets its skip slots
  // (room for LIST_FAN_MAX).
  bool peekReport(ListReport& out, uint8_t* slots, int& nSlots);
  // Removes the record peekReport gave, once it is sent or out of tries. If
  // a full ring dropped that record meanwhile, nothing goes: the next record
  // was never sent.
  void popReport();

  // --- any task
  // Ends the list: ended to the ring, the record cleared, generation + 1.
  // untakenToo false: a list the runner has not taken yet is left alone (a
  // clip lease ends only a list the runner took). False when nothing ended.
  bool cancel(holofan::ListWhy why, bool untakenToo = true);
  // The start was refused: refused to the ring, none's last = refused, the
  // record cleared if taken, generation + 1. False for a stale generation.
  bool refuse(uint32_t gen, holofan::ListRefuse why);
  bool current(uint32_t gen) const;                // gen is the live list's
  uint32_t gen() const;
  ListState state() const;
  uint32_t dropped() const;

  // --- MCU task (the runner)
  // The request into the record (an empty pool, no entry yet), sealed; false
  // unless gen is live and not yet taken. acceptedAt: when the mesh took it.
  bool take(uint32_t gen, uint32_t& acceptedAt);
  // The record's position (resealed), the state and the report (to the
  // starter, with the list's id), together; false and nothing written when
  // gen is stale or p is not a position in the record (cur or next out of
  // range, PLAYING without cur, IDLE: an end goes through finish).
  bool commit(uint32_t gen, const ListProgress& p, const ListReport* report);
  // Ends the list with the runner's reason (mcu= only with why=power), as
  // cancel does. False for a stale generation.
  bool finish(uint32_t gen, holofan::ListWhy why, ListMcu mcu = ListMcu::NONE);
  // The record itself (no lock: the pointer never changes after attach). The
  // runner writes the pool only between take and started.
  ListRecord& record();

 private:
  void lock() const;
  void unlock() const;
  void pushLocked(const ListReport& r);
  ListReport endedLocked(holofan::ListWhy why, ListMcu mcu) const;
  void closeLocked(holofan::ListWhy last);       // IDLE, record cleared, none's last; the caller moves gen on
  bool liveLocked(uint32_t gen) const;

  ListRecord* rec_;
  ListLock lock_;
  holofan::ListRequest req_;       // the request until the runner takes it
  uint32_t gen_;
  uint32_t id_;                    // the live list's id
  uint32_t acceptedAt_;
  uint32_t dueAt_;                 // when the next change is due (PLAYING)
  uint32_t lastId_;                // none: the last start since boot
  uint32_t dropped_;
  ListReport ring_[LIST_REPORT_QUEUE];
  uint8_t head_, count_;
  uint8_t staleStarted_;           // bit i: ring_[i] is a started whose pool a newer list took
  bool peeked_;                    // the head is the record peekReport last gave
  uint8_t starter_;
  ListState state_;
  bool taken_;                     // the record holds the live list
  bool lastKnown_;
  holofan::ListWhy lastWhy_;
};
static_assert(std::is_trivially_default_constructible<ListMailbox>::value, "a static mailbox lands in .bss");

}  // namespace fanlogic
#endif
