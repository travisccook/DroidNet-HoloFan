// The clip list's report lines (HoloFan 0.9.22). Each is one console line,
// "[list] <kind> <key>=<value> ...", at most 160 characters, sent as RTERM to
// the list's starter (an #HLFI answer: to the asker). Keys are always written
// in the order below. Ids are 8 hex digits, slots and e two digits.
//
//   STARTED   [list] started id=<id> n=<kept> e=<EE> skip=<slots|->
//   WAITING   [list] waiting id=<id>
//   ALREADY   [list] already id=<id> pos=<p>/<n> lap=<l>
//   REFUSED   [list] refused id=<id> why=<busy|nomcu|timeout|names|noslot>
//   CLIP      [list] clip id=<id> pos=<p>/<n> lap=<l> slot=<SS> try=<1|2> conf=<reply|playinfo> ms=<ms> late=<ms>
//   MISSED    [list] missed id=<id> pos=<p>/<n> lap=<l> slot=<SS> ms=<ms> late=<ms>
//   ENDED     [list] ended id=<id> why=<reason> pos=<p>/<n> lap=<l>[ mcu=<same|new|->]
//   RESUMED   [list] resumed id=<id> pos=<p>/<n> lap=<l> slot=<SS> next=<ms>
//   PLAYING   [list] playing id=<id> pos=<p>/<n> lap=<l> slot=<SS> next=<ms> e=<EE> slots=<SS...>
//   STARTING  [list] starting id=<id>
//   NONE      [list] none id=<id|-> last=<reason|->
//
// A report is kept as a small record, not text, until the mesh task sends it:
// the skip and slots lists come from the list record when the line is written.
#ifndef FANLOGIC_LIST_REPORT_H
#define FANLOGIC_LIST_REPORT_H
#include <stddef.h>
#include <stdint.h>
#include "ClipList.h"

namespace fanlogic {

enum class ListKind : uint8_t { STARTED, WAITING, ALREADY, REFUSED, CLIP, MISSED, ENDED, RESUMED, PLAYING,
                                STARTING, NONE };
enum class ListMcu : uint8_t { NONE, SAME, NEW, DASH };           // NONE: no mcu= key

struct ListReport {                                               // one ring record, 20 bytes
  ListKind kind; uint8_t to;     // to: the node the line goes to
  uint8_t a;                     // CLIP: try; ENDED, NONE: ListWhy; REFUSED: ListRefuse; STARTED, PLAYING: early
  uint8_t b;                     // CLIP: 1 = conf playinfo; ENDED: ListMcu; NONE: 1 = id known
  uint32_t id;
  uint8_t pos, count, slot, spare;   // STARTED: count is the kept entries (n)
  uint16_t lap, late;            // late: already clamped to LIST_MS_MAX
  uint32_t ms;                   // CLIP, MISSED: ms (clamped); RESUMED, PLAYING: next
};
static_assert(sizeof(ListReport) == 20, "one ring record");

// The longest next= written: a whole clip of LIST_FRAMES_MAX frames.
constexpr uint32_t LIST_NEXT_MAX_MS = (uint32_t)holofan::LIST_FRAMES_MAX * holofan::LIST_FRAME_MS;   // 499950

uint16_t listClampMs(uint32_t ms);                                // min(ms, LIST_MS_MAX)

// Writes r's line into out (slots: STARTED's skip, PLAYING's slots; none
// writes "-"). ms and late are clamped to LIST_MS_MAX and next to
// LIST_NEXT_MAX_MS whatever r holds. Returns the length, or -1 (out then
// empty) when the line and its NUL do not fit in size.
int formatListReport(const ListReport& r, const uint8_t* slots, int nSlots, char* out, size_t size);

}  // namespace fanlogic
#endif
