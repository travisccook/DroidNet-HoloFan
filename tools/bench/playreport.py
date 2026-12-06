#!/usr/bin/env python3
"""The PlayInfo report of a meshlog.py log: what the HoloFan played, the
restarts seen in its PlayInfo answers, and the MCU lines beside each restart.

    playreport.py LOGFILE [--since HH:MM:SS] [--until HH:MM:SS]

LOGFILE is the meshlog.py log, one line per entry: "HH:MM:SS.mmm <dir> <text>"
(dir rece / sent / raw / "# ..."), as hfbench.py's docstring says. The asks
are the '#HLFXget_playinfo' lines playpoll.py (or anything else) sent; the
answers are the fan's '[TERM:16][mcu] <n> bytes: PlayInfo "<name>" <state>
<prog> <total>|' lines. This script reads only that log, so it reads a live
session's log and a copy afterwards the same way.

A restart is a PlayInfo answer whose prog is lower than the answer before for
the same clip ("restart"), or that names another clip ("move"). The MCU lines
are the '[TERM:16][mcu]' lines that are not an answer to a raw line and not a
'vt:' trace, plus any stray part of a PlayInfo answer.

Constants:
    POLL         the payload of a PlayInfo ask.
    BESIDE_S     an MCU line is beside a restart when it comes after the answer
                 before the restart and at most this long after the answer that
                 shows it (at most the 2 Hz ask interval).
    COMMANDED_S  a restart this soon after a command that can change the clip
                 is that command's; any other restart is the fan's own.
    DETECT_S     the 600 ms rule (M2): a restart counts as caught when the
                 answer that shows it came at most this long after the one
                 before.
"""
import os
import re
import statistics
import sys
from collections import namedtuple
from typing import Dict, List, Optional, Tuple

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hfbench  # noqa: E402

POLL = "#HLFXget_playinfo"
BESIDE_S = 0.5
COMMANDED_S = 3.0
DETECT_S = 0.6
CLOCK_EPS_S = 1e-6        # log times are whole ms; keeps an exact boundary inside when float sums miss it by a hair

MCU = hfbench.TERM + "[mcu] "                # the fan's lines about its MCU
ANSWER_DIRS = ("rece", "raw")                # entries that hold what the WCB printed
QUERY_RE = re.compile(r"#HLF[SQDI]|#HLZQ|#HLFX ?(?:get_playinfo|get_setting|s|md5)(?: .*)?")
CHANGES_RE = re.compile(r"#HLFT\d\d|#HLFG\d+|#HLF[NR]|#HLFX ?(?:t .+|[fe])")

Reading = namedtuple("Reading", "t name state prog total")
McuLine = namedtuple("McuLine", "t text in_reply")
Restart = namedtuple("Restart", "reading prev kind cause cause_t mcu")


def sent_payload(e) -> Optional[str]:
    """The fan payload of a 'sent' entry (';wHoloFan,<payload>'), else None."""
    if e.dir != "sent":
        return None
    m = hfbench.SENT_FAN.match(e.text)
    return m[1] if m else None


def is_query(payload: str) -> bool:
    """A payload that only reads (the firmware's rawLineMayChange queries)."""
    return QUERY_RE.fullmatch(payload) is not None


def changes_clip(payload: str) -> bool:
    """A play command, or the raw t, f (next) or e (previous) line the fan
    itself sends for them. Loop mode, pause and the queries are not."""
    return CHANGES_RE.fullmatch(payload) is not None


def reply_body(text: str) -> Optional[str]:
    """What follows '[TERM:16][mcu] <n> bytes: ' in an answer to a raw line, else None."""
    if not text.startswith(hfbench.TERM):
        return None
    m = hfbench.MCU_REPLY.match(hfbench.fan_body(text))
    return m[1] if m else None


def answer_kind(text: str) -> Optional[str]:
    """'playinfo', 'other' or 'busy' for the fan's answer to a raw line, None
    for any other text (another node's lines included)."""
    body = reply_body(text)
    if body is not None:
        return "playinfo" if hfbench.parse_playinfo(body) else "other"
    if not text.startswith(MCU):
        return None
    rest = text[len(MCU):]
    if rest.startswith("refused"):
        return "other"
    if rest.rstrip() == "busy":
        return "busy"
    return None


def readings(entries) -> List[Reading]:
    """Every PlayInfo answer, in log order."""
    out = []
    for e in entries:
        if e.dir in ANSWER_DIRS and answer_kind(e.text) == "playinfo":
            p = hfbench.parse_playinfo(reply_body(e.text))
            out.append(Reading(e.t, p["name"], p["state"], p["prog"], p["total"]))
    return out


def mcu_lines(entries) -> List[McuLine]:
    """The MCU's own lines: each '[TERM:16][mcu]' line that is not an answer
    and not a 'vt:' trace, and each part of a PlayInfo answer that is not
    empty, not the PlayInfo and not 'mculog:...' (the fan forwards those on
    their own), in log order."""
    out = []
    for e in entries:
        if e.dir not in ANSWER_DIRS or not e.text.startswith(MCU):
            continue
        kind = answer_kind(e.text)
        if kind is None:
            text = e.text[len(MCU):]
            if not text.startswith("vt:"):
                out.append(McuLine(e.t, text, False))
        elif kind == "playinfo":
            for part in reply_body(e.text).split("|"):
                part = part.strip()
                if part and not hfbench.PLAYINFO_RE.search(part) and not part.startswith("mculog:"):
                    out.append(McuLine(e.t, part, True))
    return out


def find_restarts(rd: List[Reading], entries, lines: List[McuLine]) -> Tuple[List[Restart], List[McuLine]]:
    """The restarts in rd, in order, and the MCU lines beside none of them.

    Each restart takes the latest command sent in [t - COMMANDED_S, t) that
    changes_clip and that no restart has taken yet (t: the answer that shows
    it). Each MCU line in (prev.t, t + BESIDE_S] goes to the earliest restart
    whose span holds it."""
    cmds = [(e.t, p) for e in entries for p in (sent_payload(e),) if p is not None and changes_clip(p)]
    taken = set()
    found = []                               # (reading, prev, kind, cause, cause_t)
    for prev, cur in zip(rd, rd[1:]):
        if cur.name != prev.name:
            kind = "move"
        elif cur.prog < prev.prog:
            kind = "restart"
        else:
            continue
        free = [i for i, (t, _) in enumerate(cmds)
                if i not in taken and cur.t - COMMANDED_S - CLOCK_EPS_S <= t < cur.t]
        cause = cause_t = None
        if free:
            taken.add(free[-1])
            cause_t, cause = cmds[free[-1]]
        found.append((cur, prev, kind, cause, cause_t))
    beside = [[] for _ in found]
    loose = []
    for line in lines:
        for i, (cur, prev, _, _, _) in enumerate(found):
            if prev.t < line.t <= cur.t + BESIDE_S + CLOCK_EPS_S:
                beside[i].append(line)
                break
        else:
            loose.append(line)
    return [Restart(*f, mcu) for f, mcu in zip(found, beside)], loose


def segments(rd: List[Reading], restarts: List[Restart]) -> List[List[Reading]]:
    """Runs of consecutive readings of one clip, split at each restart and at
    each change of state."""
    starts = {r.reading for r in restarts}
    out: List[List[Reading]] = []
    for r in rd:
        last = out[-1][-1] if out else None
        if last is None or r in starts or r.state != last.state or r.name != last.name:
            out.append([r])
        else:
            out[-1].append(r)
    return out


def _own_restart(r: Restart, name: str) -> bool:
    return r.kind == "restart" and r.cause is None and r.reading.name == name


def clip_stats(rd: List[Reading], restarts: List[Restart]) -> Dict[str, dict]:
    """Per clip, by first appearance: totals, states, prog after a restart,
    prog steps (sorted unique values), prog_per_s (the median over segments
    that hold two or more distinct prog values, 2 places, or None) and plays
    (seconds between neighbouring restarts that are both the clip's own
    loop-one restarts)."""
    segs = segments(rd, restarts)
    out = {}
    for name in dict.fromkeys(r.name for r in rd):
        mine = [r for r in rd if r.name == name]
        own_segs = [s for s in segs if s[0].name == name]
        rates = [(s[-1].prog - s[0].prog) / (s[-1].t - s[0].t) for s in own_segs
                 if len({r.prog for r in s}) >= 2 and s[-1].t > s[0].t]
        out[name] = {
            "totals": sorted({r.total for r in mine}),
            "states": sorted({r.state for r in mine}),
            "after_restart": sorted({r.reading.prog for r in restarts if r.reading.name == name}),
            "steps": sorted({b.prog - a.prog for s in own_segs for a, b in zip(s, s[1:]) if b.prog > a.prog}),
            "prog_per_s": round(statistics.median(rates), 2) if rates else None,
            "plays": [b.reading.t - a.reading.t for a, b in zip(restarts, restarts[1:])
                      if _own_restart(a, name) and _own_restart(b, name)],
        }
    return out
