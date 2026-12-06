#!/usr/bin/env python3
"""Ask the HoloFan what it plays (#HLFXget_playinfo) at a fixed rate, through
DroidNet's POST /api/wcb/command, between two marks in the meshlog.py log.

    playpoll.py HOST RATE SECONDS [--port P] [--log FILE]

HOST is the DroidNet Pi the WCB is plugged into: a name (".local" is added
unless it is there) or an IPv4 address. It is resolved once, before the first
ask (a .local lookup can take 5 s on macOS: see hfbench.wcb_sender).
RATE is asks a second, 0 < RATE <= 4; SECONDS is how long, 0 < SECONDS <= 600.
--port is the WCB's port on the Pi (default $HFPORT, else /dev/ttyUSB0).
--log is the meshlog.py log, which must already be running (default $HFLOG,
else /tmp/hf_mesh.log).

Each ask is ';wHoloFan,#HLFXget_playinfo' with expect_reply false. The asks
keep to a grid 1/RATE apart. When DroidNet answers late, a slot that can no
longer start before the next one is due is skipped and counted, never made up
with quicker sends. A failed send is printed and counted, and the asks go on.
Ctrl-C stops early.

The two marks, in the 'hfbench.py mark' format:
    # MARK playpoll start <RATE> Hz <SECONDS> s
    # MARK playpoll end sent=<n> failed=<k>       (after a Ctrl-C too)
The end mark comes 1 s after the last ask, so the last answers land inside
the run. The fan's answers go to the meshlog: playreport.py reads them there,
this script does not.

Exit status: 0 no failed send and no Ctrl-C (skipped slots still give 0),
1 a failed send, a Ctrl-C or a setup error, 2 a bad argument (nothing sent).
"""
import argparse
import ipaddress
import os
import sys
import time
from collections import namedtuple
from typing import Optional, Tuple

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hfbench  # noqa: E402

ASK = ";wHoloFan,#HLFXget_playinfo"
MAX_RATE = 4.0                               # asks a second (the fastest phase of the measurements)
MAX_SECONDS = 600.0
TAIL_S = 1.0                                 # after the last ask, before the end mark

Counts = namedtuple("Counts", "sent failed skipped interrupted")


def target(host: str) -> Tuple[str, Optional[str]]:
    """(name, address) for hfbench.wcb_sender: an IPv4 address as it is, else
    the name with '.local' (added when it is not there) and no address."""
    try:
        ipaddress.IPv4Address(host)
        return host, host
    except ValueError:
        pass
    return (host, None) if host.lower().endswith(".local") else (host + ".local", None)


def _number(text: str, what: str, most: float) -> float:
    try:
        value = float(text)
    except ValueError:
        value = float("nan")
    if not 0 < value <= most:                # nan fails this too
        raise argparse.ArgumentTypeError(f"{what} {text!r}: want a number more than 0 and at most {most:g}")
    return value


def check_rate(text: str) -> float:
    """RATE's type: asks a second, 0 < RATE <= MAX_RATE."""
    return _number(text, "rate", MAX_RATE)


def check_seconds(text: str) -> float:
    """SECONDS' type: 0 < SECONDS <= MAX_SECONDS."""
    return _number(text, "seconds", MAX_SECONDS)


def start_label(rate: float, seconds: float) -> str:
    return f"playpoll start {rate:g} Hz {seconds:g} s"


def end_label(counts: Counts) -> str:
    return f"playpoll end sent={counts.sent} failed={counts.failed}"


def poll(send, rate, seconds, now=time.monotonic, sleep=time.sleep, out=print) -> Counts:
    """Send ASK in slot k, due at t0 + k / rate, for every k / rate < seconds.
    A send starts at max(its due time, the last start + 1 / rate, now), where
    the last start is that same planned time, not the moment sleep returned,
    so sleep waking a few ms late never builds up; a slot that would start at
    or after the next one's due time is skipped. send(cmd) returns True or
    what went wrong; only failures are printed. Ctrl-C ends the loop and
    returns the counts so far."""
    period = 1.0 / rate
    sent = failed = skipped = 0
    interrupted = False
    t0 = now()
    last = float("-inf")                     # when the last send was due to start
    k = 0
    try:
        while k / rate < seconds:
            start = max(t0 + k / rate, last + period, now())
            if start >= t0 + (k + 1) / rate:
                skipped += 1
            else:
                wait = start - now()
                if wait > 0:
                    sleep(wait)
                last = start                 # not now(): a late wake from sleep must not move the grid
                ok = send(ASK)
                sent += 1
                if ok is not True:
                    failed += 1
                    out(f"{hfbench.stamp(time.time())} >>> {ASK} {ok}")
            k += 1
    except KeyboardInterrupt:
        interrupted = True
    return Counts(sent, failed, skipped, interrupted)


def main(argv=None, sleep=time.sleep) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("host", help="the DroidNet Pi the WCB is plugged into: a name or an IPv4 address")
    p.add_argument("rate", type=check_rate, help=f"asks a second, more than 0 and at most {MAX_RATE:g}")
    p.add_argument("seconds", type=check_seconds, help=f"how long to ask, more than 0 and at most {MAX_SECONDS:g}")
    p.add_argument("--port", type=hfbench.check_port, default=hfbench.wcb_port(),
                   help="the WCB's port on the Pi (default $HFPORT, else /dev/ttyUSB0)")
    p.add_argument("--log", default=hfbench.DEFAULT_LOG,
                   help="the meshlog.py log the marks go in (default $HFLOG, else /tmp/hf_mesh.log)")
    args = p.parse_args(argv)

    if not os.path.exists(args.log):
        print(f"no log {args.log}: start it first: python3 tools/bench/meshlog.py HOST {args.log} &")
        return 1
    name, ip = target(args.host)
    try:
        send = hfbench.wcb_sender(name, ip, port=args.port)
    except (OSError, UnicodeError) as e:     # UnicodeError: a malformed name ('HOST.' -> 'HOST..local')
        print(f"cannot resolve {name}: {e}")
        return 1
    if ip is None:
        print(f"{name} -> {send.ip}")

    print(hfbench.append_mark(args.log, start_label(args.rate, args.seconds)))
    counts = Counts(0, 0, 0, False)
    try:
        counts = poll(send, args.rate, args.seconds)
        sleep(TAIL_S)                        # the last answers land before the end mark
    except KeyboardInterrupt:                # in the tail wait: it only ends the wait
        counts = counts._replace(interrupted=True)
    finally:
        print(hfbench.append_mark(args.log, end_label(counts)))
        print(f"sent {counts.sent}, failed {counts.failed}, skipped {counts.skipped}"
              + (", interrupted" if counts.interrupted else ""))
    return 0 if counts.failed == 0 and not counts.interrupted else 1


if __name__ == "__main__":
    sys.exit(main())
