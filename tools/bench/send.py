#!/usr/bin/env python3
"""Fire-and-forget WCB commands through DroidNet.
Usage: send.py HOST cmd [cmd ...] [--port P] (0.4 s apart)
--port: the WCB's port on the Pi (default $HFPORT, else /dev/ttyUSB0)."""
import argparse
import json
import os
import sys
import time
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hfbench  # noqa: E402

GAP_S = 0.4                                  # between commands


def request(host: str, cmd: str, port: str) -> urllib.request.Request:
    """DroidNet's POST /api/wcb/command for cmd, verbatim, to the WCB on port."""
    body = json.dumps({"port": port, "command": cmd, "expect_reply": False}).encode()
    return urllib.request.Request(f"http://{host}.local/api/wcb/command", body, {"Content-Type": "application/json"})


def main(argv=None, sleep=time.sleep) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("host", help="the DroidNet Pi the WCB is plugged into")
    p.add_argument("cmd", nargs="+", help="sent as typed (no prefix)")
    p.add_argument("--port", type=hfbench.check_port, default=hfbench.wcb_port(),
                   help="the WCB's port on the Pi (default $HFPORT, else /dev/ttyUSB0)")
    args = p.parse_args(argv)
    failed = 0
    for c in args.cmd:
        try:
            with urllib.request.urlopen(request(args.host, c, args.port), timeout=10) as r:
                ok = json.load(r).get("success")
        except Exception as e:
            ok = repr(e)                     # a timeout or a refused connection: say so, send the rest
        failed += ok is not True
        print(time.strftime("%H:%M:%S"), ">>>", c, ok)
        sleep(GAP_S)
    if failed:
        print(f"{failed} of {len(args.cmd)} commands were not sent", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
