#!/usr/bin/env python3
"""Tests for --port on meshlog.py and send.py: the WebSocket URL, the log
lines, the request body and the exit status, with fake network calls only (any
real one fails the test) and without the websockets package. Run:
    python3 -B -m unittest discover -s tools/bench -p 'test_port_option.py'
"""
import contextlib
import io
import json
import os
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hfbench  # noqa: E402

import meshlog  # noqa: E402
import send  # noqa: E402


def no_network(*a, **k):
    raise AssertionError("a test tried to use the network")


class Base(unittest.TestCase):
    def setUp(self):
        for target in ("socket.getaddrinfo", "urllib.request.urlopen"):
            p = mock.patch(target, side_effect=no_network)
            p.start()
            self.addCleanup(p.stop)
        env = mock.patch.dict(os.environ)             # a port exported in the shell changes no test
        env.start()
        self.addCleanup(env.stop)
        os.environ.pop("HFPORT", None)


class MeshlogTest(Base):
    def test_url_is_todays_by_default(self):
        self.assertEqual(meshlog.ws_url("HOST", "/dev/ttyUSB0"),
                         "ws://HOST.local:8080/api/serial/ws?port=/dev/ttyUSB0&baud=115200&readonly=true")

    def test_other_ports_are_quoted(self):
        self.assertEqual(meshlog.ws_url("HOST", "/dev/serial/by-path/platform-3f980000.usb-usb-0:1.2:1.0-port0"),
                         "ws://HOST.local:8080/api/serial/ws?port=/dev/serial/by-path/"
                         "platform-3f980000.usb-usb-0%3A1.2%3A1.0-port0&baud=115200&readonly=true")

    def test_options(self):
        o = meshlog.options(["HOST", "mesh.log"])
        self.assertEqual((o.host, o.logfile, o.port), ("HOST", "mesh.log", "/dev/ttyUSB0"))
        os.environ["HFPORT"] = "/dev/ttyACM0"
        self.assertEqual(meshlog.options(["HOST", "mesh.log"]).port, "/dev/ttyACM0")
        self.assertEqual(meshlog.options(["HOST", "mesh.log", "--port", "/dev/ttyUSB1"]).port, "/dev/ttyUSB1")
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            meshlog.options(["HOST", "mesh.log", "--port", "ttyUSB0"])

    def test_entry_text_is_todays_format(self):
        t = meshlog.entry_text
        self.assertEqual(t(json.dumps({"direction": "received", "line": "[TERM:16][mcu] busy"})),
                         "rece [TERM:16][mcu] busy")
        self.assertEqual(t(json.dumps({"direction": "sent", "line": ";wHoloFan,#HLFS"})), "sent ;wHoloFan,#HLFS")
        self.assertIsNone(t(json.dumps({"replay": True, "line": "old"})))
        self.assertIsNone(t(json.dumps({"status": "connected"})))
        self.assertEqual(t("not json"), "raw not json")
        self.assertEqual(t("[1, 2]"), "raw [1, 2]")
        self.assertEqual(len(t(json.dumps({"direction": "received", "line": "x" * 500}))), 405)

    def test_without_websockets_it_stops_at_once(self):
        with tempfile.TemporaryDirectory() as d:
            path, err = os.path.join(d, "mesh.log"), io.StringIO()
            with mock.patch.dict(sys.modules, {"websockets": None}), contextlib.redirect_stderr(err):
                self.assertEqual(meshlog.main(["HOST", path]), 1)
            self.assertIn("pip install websockets", err.getvalue())
            self.assertFalse(os.path.exists(path))

    def test_a_mistyped_hfport_is_refused(self):
        os.environ["HFPORT"] = "ttyUSB0"
        with tempfile.TemporaryDirectory() as d:
            path, err = os.path.join(d, "mesh.log"), io.StringIO()
            with contextlib.redirect_stderr(err), self.assertRaises(SystemExit) as cm:
                meshlog.main(["HOST", path])
            self.assertEqual(cm.exception.code, 2)
            self.assertIn("(from --port or $HFPORT)", err.getvalue())
            self.assertFalse(os.path.exists(path))

    def test_write_line(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "mesh.log")
            meshlog.write_line(path, "# connected", now=lambda: 1700000000.25)
            with open(path) as f:
                self.assertEqual(f.read(), hfbench.stamp(1700000000.25) + " # connected\n")

    def test_follow_logs_and_reconnects_as_today(self):
        # follow() writes today's '# connected' and '# ws error <repr>; reconnecting'
        # lines and waits 2 s before trying again
        class Stop(BaseException):
            pass

        class Conn:
            def __init__(self, messages):
                self.messages = messages

            async def __aenter__(self):
                return self

            async def __aexit__(self, *exc):
                return False

            async def _messages(self):
                for m in self.messages:
                    if isinstance(m, Exception):
                        raise m
                    yield m

            def __aiter__(self):
                return self._messages()

        opened, waits = [], []

        def connect(url, open_timeout):
            opened.append((url, open_timeout))
            if len(opened) == 1:
                return Conn([json.dumps({"direction": "received", "line": "[TERM:16] hello"}),
                             json.dumps({"direction": "sent", "line": ";wHoloFan,#HLFS"}).encode(),
                             json.dumps({"replay": True, "line": "old"}),
                             ConnectionError("dropped")])
            raise OSError("refused")

        async def sleep(s):
            waits.append(s)
            if len(waits) == 2:
                raise Stop

        url = meshlog.ws_url("HOST", "/dev/ttyUSB0")
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "mesh.log")
            with mock.patch.object(meshlog.asyncio, "sleep", sleep), self.assertRaises(Stop):
                meshlog.asyncio.run(meshlog.follow(url, path, mock.Mock(connect=connect)))
            with open(path) as f:
                lines = f.read().splitlines()
        for line in lines:
            self.assertRegex(line, r"^\d\d:\d\d:\d\d\.\d{3} ")
        self.assertEqual([line.split(" ", 1)[1] for line in lines],
                         ["# connected", "rece [TERM:16] hello", "sent ;wHoloFan,#HLFS",
                          "# ws error ConnectionError('dropped'); reconnecting",
                          "# ws error OSError('refused'); reconnecting"])
        self.assertEqual((opened, waits), ([(url, 10)] * 2, [2, 2]))


class SendTest(Base):
    def run_send(self, argv, urlopen):
        out, err = io.StringIO(), io.StringIO()
        with mock.patch("urllib.request.urlopen", urlopen), contextlib.redirect_stdout(out), \
                contextlib.redirect_stderr(err):
            rc = send.main(argv, sleep=lambda s: None)
        return rc, out.getvalue(), err.getvalue()

    def test_posts_the_port(self):
        posted = []

        def urlopen(req, timeout):
            posted.append((req.full_url, json.loads(req.data)))
            return io.BytesIO(b'{"success": true}')

        rc, out, _ = self.run_send(["HOST", "#HLFS", "--port", "/dev/ttyACM0"], urlopen)
        self.assertEqual(rc, 0)
        self.assertEqual(posted, [("http://HOST.local/api/wcb/command",
                                   {"port": "/dev/ttyACM0", "command": "#HLFS", "expect_reply": False})])
        self.assertIn(">>> #HLFS True", out)
        os.environ["HFPORT"] = "/dev/ttyUSB1"
        self.run_send(["HOST", "#HLFQ"], urlopen)
        del os.environ["HFPORT"]
        self.run_send(["HOST", "#HLFQ"], urlopen)
        self.assertEqual([body["port"] for _, body in posted[1:]], ["/dev/ttyUSB1", "/dev/ttyUSB0"])

    def test_a_failed_send_is_reported_and_the_rest_go(self):
        calls = []

        def urlopen(req, timeout):
            calls.append(req)
            if len(calls) == 1:
                raise OSError("no route")
            return io.BytesIO(b'{"success": true}')

        rc, _, err = self.run_send(["HOST", "#HLFS", "#HLFQ"], urlopen)
        self.assertEqual((rc, len(calls)), (1, 2))
        self.assertIn("1 of 2 commands were not sent", err)

    def test_a_bad_port_is_refused_before_sending(self):
        with self.assertRaises(SystemExit):
            self.run_send(["HOST", "#HLFS", "--port", "ttyUSB0"], no_network)

    def test_a_mistyped_hfport_is_refused_before_sending(self):
        os.environ["HFPORT"] = "ttyUSB0"
        err = io.StringIO()
        with mock.patch("urllib.request.urlopen", no_network), contextlib.redirect_stderr(err), \
                self.assertRaises(SystemExit) as cm:
            send.main(["HOST", "#HLFS"], sleep=lambda s: None)
        self.assertEqual(cm.exception.code, 2)
        self.assertIn("(from --port or $HFPORT)", err.getvalue())


if __name__ == "__main__":
    unittest.main()
