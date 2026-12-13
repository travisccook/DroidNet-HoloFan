#include "ListMailbox.h"
#include <string.h>

namespace fanlogic {

using holofan::ListRefuse;
using holofan::ListWhy;

namespace {

constexpr uint8_t RING = (uint8_t)LIST_REPORT_QUEUE;

// One pass over the entries: how many are kept, entry's position among them
// (0: skipped or none) and, when slots is not null, the kept entries' slots.
int keptPos(const ListRecord& r, int entry, int& pos, uint8_t* slots) {
  int kept = 0;
  pos = 0;
  for (int i = 0; i < listEntries(r); i++) {
    if (!listEntryKept(r, i)) continue;
    if (slots) slots[kept] = r.slot[i];
    kept++;
    if (i == entry) pos = kept;
  }
  return kept;
}

}  // namespace

void ListMailbox::lock() const {
  if (lock_.take) lock_.take();
}

void ListMailbox::unlock() const {
  if (lock_.give) lock_.give();
}

void ListMailbox::attach(ListRecord* rec, ListLock lock) {
  rec_ = rec;
  lock_ = lock;
  if (rec_ && listRecordValid(*rec_)) {
    id_ = rec_->id;
    starter_ = rec_->starter;
    state_ = ListState::STARTING;
    taken_ = true;
    gen_ = 1;
  } else {
    if (rec_) listRecordClear(*rec_);
    state_ = ListState::IDLE;
    taken_ = false;
    gen_ = 0;
  }
}

bool ListMailbox::liveLocked(uint32_t gen) const { return state_ != ListState::IDLE && gen == gen_; }

void ListMailbox::pushLocked(const ListReport& r) {
  if (count_ == RING) {                       // full: the oldest goes, so the newest (an ended) stays
    head_ = (uint8_t)((head_ + 1) % RING);
    count_--;
    dropped_++;
    peeked_ = false;                          // it was the record the mesh may be sending
  }
  const uint8_t i = (uint8_t)((head_ + count_) % RING);
  ring_[i] = r;
  staleStarted_ = (uint8_t)(staleStarted_ & ~(1u << i));
  count_++;
}

ListReport ListMailbox::endedLocked(ListWhy why, ListMcu mcu) const {
  ListReport r{};
  r.kind = ListKind::ENDED;
  r.to = starter_;
  r.a = (uint8_t)why;
  r.b = (uint8_t)(why == ListWhy::POWER ? mcu : ListMcu::NONE);   // mcu= only with why=power
  r.id = id_;
  int pos = 0, kept = 0;
  if (taken_ && rec_ && rec_->cur != LIST_NO_ENTRY) kept = keptPos(*rec_, rec_->cur, pos, nullptr);
  if (pos > 0) {
    r.pos = (uint8_t)pos;
    r.count = (uint8_t)kept;
    r.lap = rec_->lap;
  } else {                                    // no entry has played: 0/<the request's entries> lap=0
    r.count = taken_ && rec_ ? rec_->count : req_.count;
  }
  return r;
}

void ListMailbox::closeLocked(ListWhy last) {
  if (taken_ && rec_) listRecordClear(*rec_);
  lastId_ = id_;
  lastWhy_ = last;
  lastKnown_ = true;
  state_ = ListState::IDLE;
  taken_ = false;
  dueAt_ = 0;
}

ListPutResult ListMailbox::put(const holofan::ListRequest& req, uint8_t sender, uint32_t now) {
  ListPutResult out{};
  out.reply.kind = ListKind::WAITING;
  out.reply.to = sender;
  out.reply.id = req.id;
  lock();
  if (state_ == ListState::PLAYING && id_ == req.id) {
    out.kind = ListPut::ALREADY;
    int pos = 0;
    const int kept = keptPos(*rec_, rec_->cur, pos, nullptr);
    out.reply.kind = ListKind::ALREADY;
    out.reply.pos = (uint8_t)pos;
    out.reply.count = (uint8_t)kept;
    out.reply.lap = rec_->lap;
  } else if (state_ == ListState::STARTING && id_ == req.id) {
    out.kind = ListPut::WAITING;
  } else {
    if (state_ != ListState::IDLE) {          // another list: the running one ends, to its own starter
      pushLocked(endedLocked(ListWhy::HLFH, ListMcu::NONE));
      closeLocked(ListWhy::HLFH);
    }
    req_ = req;
    starter_ = sender;
    acceptedAt_ = now;
    id_ = req.id;
    gen_++;
    state_ = ListState::STARTING;
    out.kind = ListPut::NEW;
  }
  out.gen = gen_;
  unlock();
  return out;
}

ListReport ListMailbox::answer(uint32_t now, uint8_t asker, uint8_t* slots, int& nSlots) const {
  ListReport r{};
  r.to = asker;
  nSlots = 0;
  lock();
  if (state_ == ListState::IDLE) {
    r.kind = ListKind::NONE;
    r.a = (uint8_t)(lastKnown_ ? lastWhy_ : ListWhy::NONE);
    r.b = lastKnown_ ? 1 : 0;
    r.id = lastKnown_ ? lastId_ : 0;
  } else if (state_ == ListState::STARTING) {
    r.kind = ListKind::STARTING;
    r.id = id_;
  } else {
    const ListRecord& rec = *rec_;
    int pos = 0;
    const int kept = keptPos(rec, rec.cur, pos, slots);
    if (slots) nSlots = kept;
    const int32_t left = (int32_t)(dueAt_ - now);
    r.kind = ListKind::PLAYING;
    r.id = id_;
    r.a = rec.early;
    r.pos = (uint8_t)pos;
    r.count = (uint8_t)kept;
    r.slot = rec.cur < rec.count ? rec.slot[rec.cur] : 0;
    r.lap = rec.lap;
    r.ms = left > 0 ? (uint32_t)left : 0;      // 0: due now or being sent
  }
  unlock();
  return r;
}

void ListMailbox::statusField(uint8_t& pos, uint8_t& count) const {
  int p = 0, kept = 0;
  lock();
  if (state_ == ListState::PLAYING) kept = keptPos(*rec_, rec_->cur, p, nullptr);
  unlock();
  pos = (uint8_t)p;
  count = (uint8_t)(p > 0 ? kept : 0);
}

bool ListMailbox::peekReport(ListReport& out, uint8_t* slots, int& nSlots) {
  nSlots = 0;
  bool got = false;
  lock();
  while (count_ > 0 && !got) {
    const ListReport& r = ring_[head_];
    if (r.kind == ListKind::STARTED && (staleStarted_ & (1u << head_))) {   // a newer list took its pool
      head_ = (uint8_t)((head_ + 1) % RING);
      count_--;
      dropped_++;
      continue;
    }
    out = r;
    if (r.kind == ListKind::STARTED && slots && rec_) nSlots = listSkipped(*rec_, slots);
    got = true;
  }
  peeked_ = got;
  unlock();
  return got;
}

void ListMailbox::popReport() {
  lock();
  if (peeked_ && count_ > 0) {
    head_ = (uint8_t)((head_ + 1) % RING);
    count_--;
  }
  peeked_ = false;
  unlock();
}

bool ListMailbox::cancel(ListWhy why, bool untakenToo) {
  lock();
  const bool ends = state_ != ListState::IDLE && (taken_ || untakenToo);
  if (ends) {
    pushLocked(endedLocked(why, ListMcu::NONE));
    closeLocked(why);
    gen_++;
  }
  unlock();
  return ends;
}

bool ListMailbox::refuse(uint32_t gen, ListRefuse why) {
  lock();
  const bool live = liveLocked(gen);
  if (live) {
    ListReport r{};
    r.kind = ListKind::REFUSED;
    r.to = starter_;
    r.a = (uint8_t)why;
    r.id = id_;
    pushLocked(r);
    closeLocked(ListWhy::REFUSED);
    gen_++;
  }
  unlock();
  return live;
}

bool ListMailbox::current(uint32_t gen) const {
  lock();
  const bool live = liveLocked(gen);
  unlock();
  return live;
}

uint32_t ListMailbox::gen() const {
  lock();
  const uint32_t g = gen_;
  unlock();
  return g;
}

ListState ListMailbox::state() const {
  lock();
  const ListState s = state_;
  unlock();
  return s;
}

uint32_t ListMailbox::dropped() const {
  lock();
  const uint32_t d = dropped_;
  unlock();
  return d;
}

bool ListMailbox::take(uint32_t gen, uint32_t& acceptedAt) {
  lock();
  const bool ok = liveLocked(gen) && !taken_ && rec_;
  if (ok) {
    ListRecord& r = *rec_;
    memset(&r, 0, sizeof(r));                 // an empty pool; nothing left from an older list
    r.id = req_.id;
    r.starter = starter_;
    r.early = req_.early;
    r.count = req_.count;
    memcpy(r.slot, req_.slot, sizeof(r.slot));
    memcpy(r.frames, req_.frames, sizeof(r.frames));
    r.cur = LIST_NO_ENTRY;
    r.next = 0;
    r.lap = 0;
    r.nextLap = 1;
    listRecordSeal(r);
    taken_ = true;
    acceptedAt = acceptedAt_;
    for (uint8_t k = 0; k < count_; k++) {    // a started still waiting lost its pool just now
      const uint8_t i = (uint8_t)((head_ + k) % RING);
      if (ring_[i].kind == ListKind::STARTED) staleStarted_ = (uint8_t)(staleStarted_ | (1u << i));
    }
  }
  unlock();
  return ok;
}

bool ListMailbox::commit(uint32_t gen, const ListProgress& p, const ListReport* report) {
  lock();
  const bool ok = liveLocked(gen) && taken_ && rec_ && p.state != ListState::IDLE && p.next < rec_->count &&
                  (p.cur == LIST_NO_ENTRY ? p.state != ListState::PLAYING : p.cur < rec_->count);
  if (ok) {
    ListRecord& r = *rec_;
    r.cur = p.cur;
    r.next = p.next;
    r.lap = p.lap;
    r.nextLap = p.nextLap;
    listRecordSeal(r);
    dueAt_ = p.dueAt;
    state_ = p.state;
    if (report) {
      ListReport x = *report;
      x.to = starter_;                        // every report of a list goes to its starter
      x.id = id_;
      pushLocked(x);
    }
  }
  unlock();
  return ok;
}

bool ListMailbox::finish(uint32_t gen, ListWhy why, ListMcu mcu) {
  lock();
  const bool live = liveLocked(gen);
  if (live) {
    pushLocked(endedLocked(why, mcu));
    closeLocked(why);
    gen_++;
  }
  unlock();
  return live;
}

ListRecord& ListMailbox::record() { return *rec_; }

}  // namespace fanlogic
