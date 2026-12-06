#!/usr/bin/env python3
"""Log every line of a WCB's USB console (DroidNet read-only WebSocket) with a timestamp.
Usage: meshlog.py HOST LOGFILE [--port P]. Reconnects on drop.
--port: the WCB's port on the Pi (default $HFPORT, else /dev/ttyUSB0)."""
import argparse
import asyncio
import json
import os
import sys
import time
import urllib.parse
from typing import Optional

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hfbench  # noqa: E402

RETRY_S = 2                                  # wait before reconnecting after a drop


def ws_url(host: str, port: str) -> str:
    """DroidNet's read-only serial WebSocket for the WCB on port (quoted: a by-path name holds ':')."""
    return (f"ws://{host}.local:8080/api/serial/ws?port={urllib.parse.quote(port, safe='/')}"
            "&baud=115200&readonly=true")


def entry_text(message: str) -> Optional[str]:
    """The log text of one WebSocket message: '<dir> <line>' for a console line,
    None for a replayed line or a message with no line, 'raw <message>' for
    anything that is not a JSON object."""
    try:
        j = json.loads(message)
    except ValueError:
        j = None
    if not isinstance(j, dict):
        return "raw " + message[:400]
    if j.get("replay") or "line" not in j:
        return None
    return f"{str(j.get('direction', ''))[:4]} {str(j['line'])[:400]}"


def write_line(path: str, text: str, now=time.time) -> None:
    """Append 'HH:MM:SS.mmm <text>' to the log (one clock read for the seconds and the milliseconds)."""
    with open(path, "a", encoding="utf-8", errors="replace") as f:
        f.write(hfbench.stamp(now()) + " " + text + "\n")


def options(argv) -> argparse.Namespace:
    """The arguments; the parser is made on each call, so $HFPORT is read then."""
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("host", help="the DroidNet Pi the WCB is plugged into")
    p.add_argument("logfile", help="the log to append to")
    p.add_argument("--port", type=hfbench.check_port, default=hfbench.wcb_port(),
                   help="the WCB's port on the Pi (default $HFPORT, else /dev/ttyUSB0)")
    return p.parse_args(argv)


async def follow(url: str, path: str, ws_module):
    """Log every message from url to path, forever; after a drop, wait RETRY_S and reconnect."""
    while True:
        try:
            async with ws_module.connect(url, open_timeout=10) as ws:
                write_line(path, "# connected")
                async for m in ws:
                    text = entry_text(m if isinstance(m, str) else m.decode(errors="replace"))
                    if text is not None:
                        write_line(path, text)
        except Exception as e:
            write_line(path, f"# ws error {e!r}; reconnecting")
            await asyncio.sleep(RETRY_S)


def main(argv=None) -> int:
    args = options(argv)
    try:
        import websockets
    except ImportError:
        print("meshlog.py needs the websockets package (the DroidNet venv's python has it)", file=sys.stderr)
        return 1
    asyncio.run(follow(ws_url(args.host, args.port), args.logfile, websockets))
    return 0


if __name__ == "__main__":
    sys.exit(main())
