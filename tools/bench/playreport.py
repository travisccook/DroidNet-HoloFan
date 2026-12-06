#!/usr/bin/env python3
"""The PlayInfo report of a meshlog.py log: what the HoloFan played, the
restarts seen in its PlayInfo answers, and the MCU lines beside each restart.

    playreport.py LOGFILE [--since HH:MM[:SS[.s]]] [--until HH:MM[:SS[.s]]]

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

The report, in this order: the playpoll windows (each 'playpoll start' mark to
the next 'playpoll end' mark, or to the last line before the next start mark
when a run has no end mark) with their counts; the PlayInfo timeline; the
restarts with the command and the MCU lines beside each; the MCU lines beside
no restart; per clip figures; the gaps in the replies; the time from each
command to its '[mcu]' reply and to the PlayInfo change; the totals, with any
meshlog outage. An ask is never paired with an answer, because one lost answer
would shift every pairing after it: 'no answer' is the raw lines sent less the
answers seen. A gap is a stretch of a run with two or more asks and no PlayInfo
answer, longer than GAP_STEPS of the run's ask spacings: between neighbouring
answers, or from the run's first ask to its first answer; or two or more asks
after the run's last answer. A meshlog outage runs from its first '# ws error' to the '# connected'
that ends it. --since and --until keep the entries whose time of day is inside
them; a --since later than the --until is a span across midnight.
Exit status: 0 printed, 1 an unreadable file or a bad time.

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
    REPLY_WINDOW_S  a command's '[mcu]' reply is the first MCU line outside a
                 reply, or answer other than PlayInfo and busy, after it, when
                 it comes at most this long after it and before the next
                 command that is not a query.
    GAP_STEPS    a gap is longer than this many ask spacings (the median
                 spacing of the run's asks): a lost answer leaves about two,
                 answers that come a little early or late leave fewer.
"""
import argparse
import bisect
import math
import os
import re
import statistics
import sys
from collections import Counter, namedtuple
from typing import Dict, List, Optional, Tuple

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hfbench  # noqa: E402

POLL = "#HLFXget_playinfo"
BESIDE_S = 0.5
COMMANDED_S = 3.0
DETECT_S = 0.6
REPLY_WINDOW_S = 5.0
GAP_STEPS = 1.5
CLOCK_EPS_S = 1e-6        # log times are whole ms; keeps an exact boundary inside when float sums miss it by a hair

MCU = hfbench.TERM + "[mcu] "                # the fan's lines about its MCU
FAN_BUSY = hfbench.TERM + "[fan] busy"       # the fan dropped a command: '[fan] busy: ...'
ANSWER_DIRS = ("rece", "raw")                # entries that hold what the WCB printed
QUERY_RE = re.compile(r"#HLF[SQDI]|#HLZQ|#HLFX ?(?:get_playinfo|get_setting|s|md5)(?: .*)?")
CHANGES_RE = re.compile(r"#HLFT\d\d|#HLFG\d+|#HLF[NR]|#HLFX ?(?:t .+|[fe])")
HLFT_RE = re.compile(r"#HLFT\d\d")
RAW_T_RE = re.compile(r"#HLFX ?t ")
START_RE = re.compile(r"MARK playpoll start(?: (.*))?")
END_RE = re.compile(r"MARK playpoll end(?: .*)?")

Outage = namedtuple("Outage", "t end n")
Reading = namedtuple("Reading", "t name state prog total")
McuLine = namedtuple("McuLine", "t text in_reply")
Restart = namedtuple("Restart", "reading prev kind cause cause_t mcu")
Gap = namedtuple("Gap", "t end asks trailing")
CmdTime = namedtuple("CmdTime", "t payload group mcu_s change_s")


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


def own_mcu_text(e) -> Optional[str]:
    """The text after '[TERM:16][mcu] ' of a received line that is not an
    answer and not a 'vt:' trace (an MCU line outside a reply), else None."""
    if e.dir not in ANSWER_DIRS or not e.text.startswith(MCU) or answer_kind(e.text) is not None:
        return None
    text = e.text[len(MCU):]
    return None if text.startswith("vt:") else text


def mcu_lines(entries) -> List[McuLine]:
    """The MCU's own lines: each '[TERM:16][mcu]' line that is not an answer
    and not a 'vt:' trace, and each part of a PlayInfo answer that is not
    empty, not the PlayInfo and not 'mculog:...' (the fan forwards those on
    their own), in log order."""
    out = []
    for e in entries:
        text = own_mcu_text(e)
        if text is not None:
            out.append(McuLine(e.t, text, False))
        elif e.dir in ANSWER_DIRS and answer_kind(e.text) == "playinfo":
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


def ask_counts(entries) -> Dict[str, int]:
    """asks (POLL sent), raw (sent payloads starting '#HLFX'), the answers by
    answer_kind (playinfo, busy, other), none (raw lines less those answers,
    at least 0) and fan_busy ('[TERM:16][fan] busy' lines)."""
    sent = [p for p in map(sent_payload, entries) if p is not None]
    counts = {"asks": sent.count(POLL), "raw": sum(p.startswith("#HLFX") for p in sent),
              "playinfo": 0, "busy": 0, "other": 0, "fan_busy": 0}
    for e in entries:
        if e.dir not in ANSWER_DIRS:
            continue
        kind = answer_kind(e.text)
        if kind is not None:
            counts[kind] += 1
        elif e.text.startswith(FAN_BUSY):
            counts["fan_busy"] += 1
    counts["none"] = max(0, counts["raw"] - counts["playinfo"] - counts["busy"] - counts["other"])
    return counts


def gaps(entries, rd: List[Reading]) -> List[Gap]:
    """The gaps of each run, a run being the entries from one 'playpoll start'
    mark to the next (and those before the first): see run_gaps."""
    asks = [e.t for e in entries if sent_payload(e) == POLL]     # in time order, as entries are
    edges = [-math.inf] + [e.t for e in entries if e.dir == "#" and START_RE.fullmatch(e.text)] + [math.inf]
    out = []
    for lo, hi in zip(edges, edges[1:]):
        out += run_gaps([t for t in asks if lo <= t < hi], [r for r in rd if lo <= r.t < hi])
    return out


def run_gaps(asks: List[float], rd: List[Reading]) -> List[Gap]:
    """One run's gaps, from its POLL ask times and readings (each in time
    order), when it has two or more asks: each pair of neighbouring readings
    with two or more asks in (a.t, b.t] and more than GAP_STEPS median ask
    spacings apart; the same from the first ask to the first reading; and
    two or more asks after the last reading, or with no reading at all
    (trailing: to the last ask)."""
    if len(asks) < 2:
        return []
    if not rd:
        return [Gap(asks[0], asks[-1], len(asks), True)]
    longest = GAP_STEPS * statistics.median(b - a for a, b in zip(asks, asks[1:])) + CLOCK_EPS_S
    out = []
    lead = bisect.bisect_right(asks, rd[0].t)
    if lead >= 2 and rd[0].t - asks[0] > longest:
        out.append(Gap(asks[0], rd[0].t, lead, False))
    for a, b in zip(rd, rd[1:]):
        n = bisect.bisect_right(asks, b.t) - bisect.bisect_right(asks, a.t)
        if n >= 2 and b.t - a.t > longest:
            out.append(Gap(a.t, b.t, n, False))
    after = asks[bisect.bisect_right(asks, rd[-1].t):]
    if len(after) >= 2:
        out.append(Gap(rd[-1].t, after[-1], len(after), True))
    return out


def windows(entries) -> List[Tuple[float, float, str]]:
    """(start, end, label) from each '# MARK playpoll start <label>' to the
    next '# MARK playpoll end ...'. When another start mark or the end of the
    log comes first (a run killed with no end mark, or one still running), the
    window ends at the last entry before it and ' (no end mark)' follows the
    label. An end with no start before it is ignored."""
    out = []
    for i, e in enumerate(entries):
        m = START_RE.fullmatch(e.text) if e.dir == "#" else None
        if not m:
            continue
        last, end = e, None
        for x in entries[i + 1:]:
            if x.dir == "#" and END_RE.fullmatch(x.text):
                end = x
                break
            if x.dir == "#" and START_RE.fullmatch(x.text):
                break
            last = x
        label = m[1] or ""
        out.append((e.t, end.t, label) if end else (e.t, last.t, label + " (no end mark)"))
    return out


def outages(entries) -> List[Outage]:
    """hfbench.analyze's meshlog outages, each running on to the '# connected'
    that ends it: lines are missing until meshlog is back, which can be 12 s
    after the last '# ws error' (meshlog's 2 s wait, then a connect of up to
    10 s). An outage meshlog never came back from ends at its last error."""
    back = [e.t for e in entries if e.dir == "#" and e.text == "connected"]
    out = []
    for o in hfbench.analyze(entries).outages:
        i = bisect.bisect_left(back, o.end)
        out.append(Outage(o.t, back[i] if i < len(back) else o.end, o.n))
    return out


def command_group(payload: str) -> str:
    """'#HLFT' for any slot's #HLFTnn, '#HLFXt' for a raw t line, else the payload."""
    if HLFT_RE.fullmatch(payload):
        return "#HLFT"
    if RAW_T_RE.match(payload):
        return "#HLFXt"
    return payload


def command_times(entries, restarts: List[Restart]) -> List[CmdTime]:
    """Each sent payload that is not a query, with mcu_s, the time to the
    first MCU line outside a reply or 'other' answer after it, when that line
    comes within REPLY_WINDOW_S and before the next sent payload that is not a
    query (else None), and change_s, the time to the restart credited to it
    (else None)."""
    sent = [(i, p) for i, e in enumerate(entries) for p in (sent_payload(e),) if p is not None and not is_query(p)]
    credited = {(r.cause_t, r.cause): r.reading.t for r in restarts if r.cause is not None}
    out = []
    for k, (i, payload) in enumerate(sent):
        t = entries[i].t
        stop = sent[k + 1][0] if k + 1 < len(sent) else len(entries)
        mcu_s = None
        for e in entries[i + 1:stop]:
            if e.t - t > REPLY_WINDOW_S + CLOCK_EPS_S:
                break
            if e.dir in ANSWER_DIRS and (own_mcu_text(e) is not None or answer_kind(e.text) == "other"):
                mcu_s = e.t - t
                break
        change_t = credited.get((t, payload))
        out.append(CmdTime(t, payload, command_group(payload), mcu_s, None if change_t is None else change_t - t))
    return out


def p95(values) -> Optional[float]:
    """The nearest-rank 95th percentile, None for no values."""
    v = sorted(values)
    return v[math.ceil(0.95 * len(v)) - 1] if v else None


# ------------------------------------------------------------------ report

def _list(values) -> str:
    return ", ".join(str(v) for v in values) or "-"


def _times(values) -> str:
    """' (median <s> s, p95 <s> s)', or '' for no values."""
    return f" (median {statistics.median(values):.2f} s, p95 {p95(values):.2f} s)" if values else ""


def _signed(seconds: float) -> str:
    return f"{round(seconds, 2) + 0.0:+.2f}"          # + 0.0: no '-0.00'


def _window_lines(entries, rs: List[Restart], spans: List[Outage]) -> List[str]:
    out = []
    for start, end, label in windows(entries):
        c = ask_counts([e for e in entries if start <= e.t <= end])
        n = sum(start <= r.reading.t <= end for r in rs)
        outage = any(o.t <= end and o.end >= start for o in spans)
        out.append(f"{hfbench.fmt_clock(start)}-{hfbench.fmt_clock(end)}  {label}: asks {c['asks']}, "
                   f"PlayInfo {c['playinfo']}, [mcu] busy {c['busy']}, other answers {c['other']}, "
                   f"no answer {c['none']}, [fan] busy {c['fan_busy']}, restarts {n}"
                   + (" (meshlog outage inside)" if outage else ""))
    return out


def _timeline_lines(segs: List[List[Reading]]) -> List[str]:
    return [f"{hfbench.fmt_clock(s[0].t)}-{hfbench.fmt_clock(s[-1].t)}  {s[0].name}  {s[0].state}  "
            f"prog {s[0].prog}-{s[-1].prog} of {s[-1].total}  ({len(s)} replies)" for s in segs]


def _restart_lines(rs: List[Restart]) -> List[str]:
    if not rs:
        return []
    out = []
    for r in rs:
        new = f"{r.reading.name} " if r.kind == "move" else ""
        mcu = " | ".join(f"{m.text} ({_signed(m.t - r.reading.t)} s)" for m in r.mcu) or "none"
        out.append(f"{hfbench.fmt_clock(r.reading.t)}  {r.kind}  {r.prev.name} {r.prev.prog}/{r.prev.total} -> "
                   f"{new}{r.reading.prog}/{r.reading.total}  seen within {r.reading.t - r.prev.t:.2f} s  "
                   f"{'own' if r.cause is None else 'after ' + r.cause}  MCU: {mcu}")
    own = [r for r in rs if r.cause is None]
    caught = sum(r.reading.t - r.prev.t <= DETECT_S + CLOCK_EPS_S for r in rs)
    out.append(f"restarts {len(rs)}: own {len(own)} (with an MCU line beside: {sum(bool(r.mcu) for r in own)}), "
               f"after a command {len(rs) - len(own)}; seen within {DETECT_S:g} s: {caught} of {len(rs)}")
    texts = Counter(m.text for r in own for m in r.mcu)
    out.append("MCU texts beside own restarts: "
               + (", ".join(f'"{text}" x{n}' for text, n in texts.most_common()) or "none"))
    return out


def _loose_lines(loose: List[McuLine]) -> List[str]:
    return [f"{hfbench.fmt_clock(m.t)}  {m.text}" + ("  (in a PlayInfo reply)" if m.in_reply else "") for m in loose]


def _clip_lines(rd: List[Reading], rs: List[Restart], segs: List[List[Reading]]) -> List[str]:
    if not rd:
        return []
    order = [s[0].name for s in segs]
    out = ["order played: " + ", ".join(n for i, n in enumerate(order) if i == 0 or n != order[i - 1])]
    for name, st in clip_stats(rd, rs).items():
        plays = st["plays"]
        loop = f"{len(plays)}, median {statistics.median(plays):.2f} s, p95 {p95(plays):.2f} s" if plays else "-"
        rate = "-" if st["prog_per_s"] is None else f"{st['prog_per_s']:.2f}"
        out.append(f"{name}: totals {_list(st['totals'])}; states {_list(st['states'])}; "
                   f"prog after a restart {_list(st['after_restart'])}; prog steps {_list(st['steps'])}; "
                   f"prog per s {rate}; loop-one plays {loop}")
    return out


def _gap_lines(found: List[Gap]) -> List[str]:
    return [f"{hfbench.fmt_clock(g.t)}-{hfbench.fmt_clock(g.end)}  {g.end - g.t:.2f} s, {g.asks} asks"
            + (" (no PlayInfo after)" if g.trailing else "") for g in found]


def _command_row(name: str, rows: List[CmdTime]) -> str:
    mcu = [c.mcu_s for c in rows if c.mcu_s is not None]
    change = [c.change_s for c in rows if c.change_s is not None]
    return (f"{name}: {len(rows)} sent; [mcu] line {len(mcu)}{_times(mcu)}; "
            f"PlayInfo change {len(change)}{_times(change)}")


def _command_lines(cts: List[CmdTime]) -> List[str]:
    groups: Dict[str, List[CmdTime]] = {}
    for c in cts:
        groups.setdefault(c.group, []).append(c)
    out = []
    for group, rows in groups.items():
        out.append(_command_row(group, rows))
        payloads = list(dict.fromkeys(c.payload for c in rows))
        if len(payloads) > 1:
            out += ["  " + _command_row(p, [c for c in rows if c.payload == p]) for p in payloads]
    return out


def _totals_lines(entries, spans: List[Outage]) -> List[str]:
    c = ask_counts(entries)
    out = [f"asks: {c['asks']} PlayInfo asks, {c['raw']} raw lines; answers: PlayInfo {c['playinfo']}, "
           f"[mcu] busy {c['busy']}, other {c['other']}; no answer {c['none']}; [fan] busy {c['fan_busy']}"]
    if spans:
        out.append("meshlog outages (lines in these spans are missing):")
        out += [f"  {hfbench.fmt_clock(o.t)} - {hfbench.fmt_clock(o.end)}  ({o.n} ws errors)" for o in spans]
    return out


def in_span(t: float, since: Optional[float], until: Optional[float]) -> bool:
    """Whether time of day t % 86400 is inside since / until (seconds since
    midnight, either None for open); a since later than the until is a span
    across midnight."""
    day = t % 86400
    if since is not None and until is not None and since > until:
        return day >= since or day <= until
    return (since is None or day >= since) and (until is None or day <= until)


def report(lines, since=None, until=None) -> List[str]:
    """The report's lines for a meshlog's lines; since / until (seconds since
    midnight) keep the entries whose time of day is inside them (in_span)."""
    entries = [e for e in hfbench.parse_log(lines) if in_span(e.t, since, until)]
    rd = readings(entries)
    rs, loose = find_restarts(rd, entries, mcu_lines(entries))
    segs = segments(rd, rs)
    spans = outages(entries)
    sections = (
        ("playpoll windows", _window_lines(entries, rs, spans)),
        ("PlayInfo timeline", _timeline_lines(segs)),
        ("restarts", _restart_lines(rs)),
        ("MCU lines not beside a restart", _loose_lines(loose)),
        ("clips", _clip_lines(rd, rs, segs)),
        ("gaps in the replies", _gap_lines(gaps(entries, rd))),
        ("command to [mcu] reply", _command_lines(command_times(entries, rs))),
        ("totals", _totals_lines(entries, spans)),
    )
    out: List[str] = []
    for title, body in sections:
        out += ([""] if out else []) + [f"== {title} =="] + (body or ["none"])
    return out


def main(argv=None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("logfile", help="the meshlog.py log")
    p.add_argument("--since", help="HH:MM[:SS[.s]]: leave out entries before this time of day")
    p.add_argument("--until", help="HH:MM[:SS[.s]]: leave out entries after this time of day")
    args = p.parse_args(argv)
    try:
        since = hfbench.parse_clock(args.since) if args.since else None
        until = hfbench.parse_clock(args.until) if args.until else None
        with open(args.logfile, encoding="utf-8", errors="replace") as f:
            lines = f.readlines()
    except (ValueError, OSError) as e:       # a bad time or file only: a fault in report() keeps its traceback
        print(f"error: {e}")
        return 1
    print("\n".join(report(lines, since, until)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
