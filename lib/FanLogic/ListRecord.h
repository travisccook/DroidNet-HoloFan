// The clip list's record (HoloFan 0.9.22). A list the fan plays survives an
// ESP reset: the request's entries, their clip names, the entry playing and
// the lap live in .noinit RAM, which keeps its bytes through every reset but a
// real power-up. Magic and CRC reject what a power-up leaves there. The record
// has no member defaults: C++ would otherwise write them at every boot.
//
// Entries are kept as the #HLFH line sent them. The name pool holds one name
// per distinct slot, found by its two slot digits. An entry whose slot has no
// name in the pool is skipped; positions count over the kept entries only.
//
// At boot, listBootFor says what to do with the record, from the reset and
// what the MCU plays. Header-only.
#ifndef FANLOGIC_LIST_RECORD_H
#define FANLOGIC_LIST_RECORD_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <type_traits>
#include "ClipList.h"
#include "Crc32.h"

namespace fanlogic {

constexpr uint32_t LIST_RECORD_MAGIC = 0x4C535431u;   // "LST1"
constexpr uint8_t  LIST_NO_ENTRY = 0xFF;              // cur: nothing confirmed yet
constexpr uint32_t LIST_PROGRESS_STEP_MS = 1011;      // one PlayInfo progress step, counted long

struct ListRecord {                                    // no member defaults: it lives in .noinit
  uint32_t magic;
  uint32_t id;                                         // holofan::listId of the request
  uint8_t  starter;                                    // the node that sent #HLFH: every report goes there
  uint8_t  early;                                      // EE, hundredths of a second
  uint8_t  count;                                      // the request's entries (1-30)
  uint8_t  spare;
  uint8_t  cur;                                        // entry playing (LIST_NO_ENTRY: none yet)
  uint8_t  next;                                       // entry to send next
  uint16_t lap;                                        // cur's lap (0: none)
  uint16_t nextLap;                                    // next's lap
  uint8_t  slot[holofan::LIST_FAN_MAX];
  uint16_t frames[holofan::LIST_FAN_MAX];
  char     names[holofan::LIST_NAMES_BYTES];           // NUL after each name; ends at an empty string or its end
  uint32_t check;                                      // CRC-32 of every byte before it
};
static_assert(std::is_trivially_default_constructible<ListRecord>::value, "no member defaults in .noinit");
static_assert(sizeof(ListRecord) == 624 && offsetof(ListRecord, check) == 620, "record layout, no padding");

inline uint32_t listRecordCheck(const ListRecord& r) { return crc32Update(0, &r, offsetof(ListRecord, check)); }

inline void listRecordSeal(ListRecord& r) {
  r.magic = LIST_RECORD_MAGIC;
  r.check = listRecordCheck(r);
}

inline bool listRecordValid(const ListRecord& r) {
  return r.magic == LIST_RECORD_MAGIC && r.count >= 1 && r.count <= holofan::LIST_FAN_MAX && r.early <= 99 &&
         (r.cur < r.count || r.cur == LIST_NO_ENTRY) && r.next < r.count && r.check == listRecordCheck(r);
}

inline void listRecordClear(ListRecord& r) { r.magic = 0; }

// The pool name for a slot: the one starting with its two digits and a '-' or
// '_' (McuProto's clipLineSlot, the rule that filled the pool). nullptr when
// the slot has none. A name the pool's end cuts short (no NUL) is not a name.
inline const char* listNameFor(const ListRecord& r, uint8_t slot) {
  if (slot > 99) return nullptr;
  const char d0 = (char)('0' + slot / 10), d1 = (char)('0' + slot % 10);
  size_t i = 0;
  while (i < holofan::LIST_NAMES_BYTES && r.names[i] != '\0') {
    const char* name = r.names + i;
    const void* nul = memchr(name, '\0', holofan::LIST_NAMES_BYTES - i);
    if (!nul) return nullptr;
    size_t len = (size_t)((const char*)nul - name);
    if (len >= 3 && name[0] == d0 && name[1] == d1 && (name[2] == '-' || name[2] == '_')) return name;
    i += len + 1;
  }
  return nullptr;
}

inline int listEntries(const ListRecord& r) { return r.count <= holofan::LIST_FAN_MAX ? r.count : 0; }

inline bool listEntryKept(const ListRecord& r, int entry) {
  return entry >= 0 && entry < listEntries(r) && listNameFor(r, r.slot[entry]) != nullptr;
}

// Entries whose slot has a name.
inline int listKept(const ListRecord& r) {
  int n = 0;
  for (int i = 0; i < listEntries(r); i++)
    if (listEntryKept(r, i)) n++;
  return n;
}

// An entry's position, 1-based among the kept entries; 0 for a skipped entry
// or none (LIST_NO_ENTRY, out of range).
inline int listPosOf(const ListRecord& r, int entry) {
  if (!listEntryKept(r, entry)) return 0;
  int pos = 0;
  for (int i = 0; i <= entry; i++)
    if (listEntryKept(r, i)) pos++;
  return pos;
}

// The next kept entry after `entry`, wrapping to the first; a wrap adds one to
// lap, which stops at LIST_LAP_MAX. An entry outside the list (-1,
// LIST_NO_ENTRY) means before the first: the first kept entry, no wrap. -1 and
// lap unchanged when no entry is kept.
inline int listNextKept(const ListRecord& r, int entry, uint16_t& lap) {
  const int n = listEntries(r);
  int i = (entry >= 0 && entry < n) ? entry + 1 : 0;
  bool wrapped = false;
  for (int k = 0; k < n; k++, i++) {
    if (i >= n) {
      i = 0;
      wrapped = true;
    }
    if (listEntryKept(r, i)) {
      if (wrapped && lap < holofan::LIST_LAP_MAX) lap++;
      return i;
    }
  }
  return -1;
}

// The skipped slots, each once, in list order, into out (room for
// LIST_FAN_MAX). Returns how many.
inline int listSkipped(const ListRecord& r, uint8_t* out) {
  int n = 0;
  for (int i = 0; i < listEntries(r); i++) {
    if (listEntryKept(r, i)) continue;
    bool seen = false;
    for (int k = 0; k < n && !seen; k++) seen = out[k] == r.slot[i];
    if (!seen) out[n++] = r.slot[i];
  }
  return n;
}

// What the boot does with the record:
//   NONE            no valid record
//   RESUME_CURRENT  not a power-on; the MCU plays entry cur's clip in loop one
//   RESUME_NEXT     not a power-on; it plays entry next's (a change sent just before the reset)
//   RESET           not a power-on; anything else: the list ends, why=reset
//   POWER_SAME      a power-on; the MCU plays cur's or next's clip in loop one (mcu=same)
//   POWER_NEW       a power-on; anything else (mcu=new)
//   POWER_NOMCU     a power-on; the MCU did not answer (mcu=-)
struct ListMcuView {
  bool answered;          // the settings and PlayInfo reads both answered
  bool loopKnown;         // the settings read gave the loop mode
  bool loopAll;
  bool playing;
  const char* name;       // PlayInfo's clip name, whole
};
enum class ListBoot : uint8_t { NONE, RESUME_CURRENT, RESUME_NEXT, RESET, POWER_SAME, POWER_NEW, POWER_NOMCU };

inline bool listMcuPlaysEntry(const ListRecord& r, int entry, const ListMcuView& mcu) {
  if (!mcu.answered || !mcu.loopKnown || mcu.loopAll || !mcu.playing || !mcu.name) return false;
  if (entry < 0 || entry >= listEntries(r)) return false;
  const char* name = listNameFor(r, r.slot[entry]);
  return name && strcmp(name, mcu.name) == 0;
}

inline ListBoot listBootFor(const ListRecord& r, bool powerOn, const ListMcuView& mcu) {
  if (!listRecordValid(r)) return ListBoot::NONE;
  const bool sameCur = r.cur != LIST_NO_ENTRY && listMcuPlaysEntry(r, r.cur, mcu);
  const bool sameNext = listMcuPlaysEntry(r, r.next, mcu);
  if (powerOn) {
    if (!mcu.answered) return ListBoot::POWER_NOMCU;
    return sameCur || sameNext ? ListBoot::POWER_SAME : ListBoot::POWER_NEW;
  }
  if (sameCur) return ListBoot::RESUME_CURRENT;
  if (sameNext) return ListBoot::RESUME_NEXT;
  return ListBoot::RESET;
}

// When the resumed entry's next change is due: the clock restarted, so the
// time played is taken from PlayInfo's progress (whole steps), assuming the
// most: tAsk + max(0, playMs - (progress + 1) * LIST_PROGRESS_STEP_MS). tAsk is
// when get_playinfo went out. A negative progress counts as 0.
inline uint32_t listResumeDue(uint32_t tAsk, uint32_t playMs, int progress) {
  const int64_t steps = progress < 0 ? 1 : (int64_t)progress + 1;
  const int64_t left = (int64_t)playMs - steps * (int64_t)LIST_PROGRESS_STEP_MS;
  return tAsk + (uint32_t)(left > 0 ? left : 0);
}

}  // namespace fanlogic
#endif
