#include "ListReport.h"
#include <stdarg.h>
#include <stdio.h>

namespace fanlogic {

namespace {

// Appends to out while it fits; one miss and the whole line is lost.
struct Line {
  char* out;
  size_t size;
  size_t len;
  bool ok;
  void add(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
  void slots(const uint8_t* s, int n);
};

void Line::add(const char* fmt, ...) {
  if (!ok) return;
  va_list ap;
  va_start(ap, fmt);
  const int n = vsnprintf(out + len, size - len, fmt, ap);
  va_end(ap);
  if (n < 0 || (size_t)n >= size - len) {
    ok = false;
    return;
  }
  len += (size_t)n;
}

void Line::slots(const uint8_t* s, int n) {
  if (!s || n <= 0) {
    add("-");
    return;
  }
  for (int i = 0; i < n; i++) add("%02u", (unsigned)s[i]);
}

const char* mcuText(ListMcu m) {
  switch (m) {
    case ListMcu::SAME: return "same";
    case ListMcu::NEW: return "new";
    case ListMcu::DASH: return "-";
    case ListMcu::NONE: break;
  }
  return "";
}

unsigned clampNext(uint32_t ms) { return (unsigned)(ms < LIST_NEXT_MAX_MS ? ms : LIST_NEXT_MAX_MS); }

}  // namespace

uint16_t listClampMs(uint32_t ms) {
  return (uint16_t)(ms < holofan::LIST_MS_MAX ? ms : holofan::LIST_MS_MAX);
}

int formatListReport(const ListReport& r, const uint8_t* slots, int nSlots, char* out, size_t size) {
  if (!out || size == 0) return -1;
  out[0] = '\0';
  Line w{out, size, 0, true};
  const unsigned long id = (unsigned long)r.id;
  const unsigned pos = r.pos, count = r.count, lap = r.lap, slot = r.slot;
  switch (r.kind) {
    case ListKind::STARTED:
      w.add("[list] started id=%08lx n=%u e=%02u skip=", id, count, (unsigned)r.a);
      w.slots(slots, nSlots);
      break;
    case ListKind::WAITING:
      w.add("[list] waiting id=%08lx", id);
      break;
    case ListKind::ALREADY:
      w.add("[list] already id=%08lx pos=%u/%u lap=%u", id, pos, count, lap);
      break;
    case ListKind::REFUSED:
      w.add("[list] refused id=%08lx why=%s", id, holofan::listRefuseText((holofan::ListRefuse)r.a));
      break;
    case ListKind::CLIP:
      w.add("[list] clip id=%08lx pos=%u/%u lap=%u slot=%02u try=%u conf=%s ms=%u late=%u", id, pos, count, lap, slot,
            (unsigned)r.a, r.b ? "playinfo" : "reply", (unsigned)listClampMs(r.ms), (unsigned)listClampMs(r.late));
      break;
    case ListKind::MISSED:
      w.add("[list] missed id=%08lx pos=%u/%u lap=%u slot=%02u ms=%u late=%u", id, pos, count, lap, slot,
            (unsigned)listClampMs(r.ms), (unsigned)listClampMs(r.late));
      break;
    case ListKind::ENDED:
      w.add("[list] ended id=%08lx why=%s pos=%u/%u lap=%u", id, holofan::listWhyText((holofan::ListWhy)r.a), pos,
            count, lap);
      if ((ListMcu)r.b != ListMcu::NONE) w.add(" mcu=%s", mcuText((ListMcu)r.b));
      break;
    case ListKind::RESUMED:
      w.add("[list] resumed id=%08lx pos=%u/%u lap=%u slot=%02u next=%u", id, pos, count, lap, slot, clampNext(r.ms));
      break;
    case ListKind::PLAYING:
      w.add("[list] playing id=%08lx pos=%u/%u lap=%u slot=%02u next=%u e=%02u slots=", id, pos, count, lap, slot,
            clampNext(r.ms), (unsigned)r.a);
      w.slots(slots, nSlots);
      break;
    case ListKind::STARTING:
      w.add("[list] starting id=%08lx", id);
      break;
    case ListKind::NONE:
      if (r.b)
        w.add("[list] none id=%08lx", id);
      else
        w.add("[list] none id=-");
      w.add(" last=%s", holofan::listWhyText((holofan::ListWhy)r.a));
      break;
    default:
      w.ok = false;
      break;
  }
  if (!w.ok) {
    out[0] = '\0';
    return -1;
  }
  return (int)w.len;
}

}  // namespace fanlogic
