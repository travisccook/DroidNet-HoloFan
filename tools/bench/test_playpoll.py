#!/usr/bin/env python3
"""Tests for playpoll.py: the send grid on a fake clock, the limits, the marks
and the exit status, with fake senders only (any real network call fails the
test). Run:
    python3 -B -m unittest discover -s tools/bench -p 'test_playpoll.py'
"""
import argparse
import contextlib
import io
import os
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hfbench  # noqa: E402
import playpoll  # noqa: E402

REAL_WCB_SENDER = hfbench.wcb_sender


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


class Clock:
    def __init__(self):
        self.t = 0.0

    def now(self):
        return self.t

    def sleep(self, s):
        self.t += max(0.0, s)


class PollTest(Base):
    def poll(self, rate, seconds, durations=(), results=()):
        clock, starts, out = Clock(), [], []
        durations, results = list(durations), list(results)

        def send(cmd):
            self.assertEqual(cmd, playpoll.ASK)
            starts.append(round(clock.t, 6))
            clock.t += durations.pop(0) if durations else 0.0
            r = results.pop(0) if results else True
            if isinstance(r, BaseException):
                raise r
            return r

        counts = playpoll.poll(send, rate, seconds, now=clock.now, sleep=clock.sleep, out=out.append)
        return starts, counts, out

    def test_on_a_fixed_grid(self):
        starts, counts, _ = self.poll(2, 2)
        self.assertEqual(starts, [0.0, 0.5, 1.0, 1.5])
        self.assertEqual(counts, playpoll.Counts(4, 0, 0, False))
        self.assertEqual(self.poll(0.5, 3)[0], [0.0, 2.0])

    def test_a_slow_send_skips_a_slot_and_never_bunches(self):
        starts, counts, _ = self.poll(2, 2, durations=[1.2])
        self.assertEqual(starts, [0.0, 1.2, 1.7])
        self.assertEqual(counts, playpoll.Counts(3, 0, 1, False))
        self.assertTrue(all(b - a >= 0.5 - 1e-9 for a, b in zip(starts, starts[1:])))

    def test_failures_are_counted_and_shown(self):
        _, counts, out = self.poll(2, 2, results=[True, "URLError('down')"])
        self.assertEqual(counts, playpoll.Counts(4, 1, 0, False))
        self.assertTrue(any("URLError('down')" in line for line in out))

    def test_ctrl_c_stops_with_the_counts_so_far(self):
        _, counts, _ = self.poll(2, 2, results=[True, True, KeyboardInterrupt()])
        self.assertEqual(counts, playpoll.Counts(2, 0, 0, True))

    def test_ctrl_c_while_waiting_for_a_slot_stops_too(self):
        clock, waits = Clock(), []

        def sleep(s):
            waits.append(s)
            raise KeyboardInterrupt

        counts = playpoll.poll(lambda cmd: True, 2, 2, now=clock.now, sleep=sleep, out=lambda line: None)
        self.assertEqual(counts, playpoll.Counts(1, 0, 0, True))
        self.assertEqual(waits, [0.5])

    def test_only_failures_are_printed(self):
        _, _, out = self.poll(2, 2)
        self.assertEqual(out, [])

    def test_a_late_wake_from_sleep_does_not_move_the_grid(self):
        # time.sleep wakes a few ms late. That must not carry into the later
        # slots: the sends would drift off the grid and count skips that
        # DroidNet never caused (the runbook's 4 Hz phase, 30 ms sends).
        clock, starts, late = Clock(), [], 0.006

        def sleep(s):
            clock.t += max(0.0, s) + late

        def send(cmd):
            starts.append(clock.t)
            clock.t += 0.030
            return True

        counts = playpoll.poll(send, 4, 180, now=clock.now, sleep=sleep, out=lambda line: None)
        self.assertEqual(counts, playpoll.Counts(720, 0, 0, False))
        for k, start in enumerate(starts):
            self.assertTrue(k / 4 - 1e-9 <= start <= k / 4 + late + 1e-9, (k, start))


class ValuesTest(Base):
    def test_the_ask_passes_hfbench_rules(self):
        self.assertEqual(playpoll.ASK, ";wHoloFan,#HLFXget_playinfo")
        self.assertEqual(hfbench.fan_command(playpoll.ASK), playpoll.ASK)

    def test_rate_and_seconds(self):
        self.assertEqual([playpoll.check_rate(r) for r in ("2", "0.5", "4")], [2.0, 0.5, 4.0])
        self.assertEqual(playpoll.check_seconds("600"), 600.0)
        for check, bad in ((playpoll.check_rate, ("0", "-1", "4.5", "x", "nan", "inf")),
                           (playpoll.check_seconds, ("0", "601", "x", "nan"))):
            for b in bad:
                with self.assertRaises(argparse.ArgumentTypeError, msg=b):
                    check(b)

    def test_labels_and_target(self):
        self.assertEqual(playpoll.start_label(2.0, 120.0), "playpoll start 2 Hz 120 s")
        self.assertEqual(playpoll.start_label(0.5, 90.0), "playpoll start 0.5 Hz 90 s")
        self.assertEqual(playpoll.end_label(playpoll.Counts(240, 1, 0, False)), "playpoll end sent=240 failed=1")
        self.assertEqual(playpoll.target("HOST"), ("HOST.local", None))
        self.assertEqual(playpoll.target("HOST.local"), ("HOST.local", None))
        self.assertEqual(playpoll.target("192.0.2.5"), ("192.0.2.5", "192.0.2.5"))


class MainTest(Base):
    def setUp(self):
        super().setUp()
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp, self.log = tmp.name, os.path.join(tmp.name, "mesh.log")
        open(self.log, "w").close()
        self.made, self.interrupt_at = [], None

        def factory(host, host_ip=None, port=None):
            sent = []

            def send(c):
                sent.append(c)
                if len(sent) == self.interrupt_at:
                    raise KeyboardInterrupt
                return True
            send.ip = host_ip or "192.0.2.2"
            self.made.append((host, host_ip, port, sent))
            return send

        for p in (mock.patch.object(playpoll, "TAIL_S", 0.0), mock.patch.object(hfbench, "wcb_sender", factory)):
            p.start()
            self.addCleanup(p.stop)

    def call(self, argv):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            rc = playpoll.main(argv)
        return rc, out.getvalue()

    def test_polls_between_two_marks(self):
        rc, _ = self.call(["HOST", "4", "0.5", "--log", self.log])
        self.assertEqual(rc, 0)
        self.assertEqual(self.made, [("HOST.local", None, "/dev/ttyUSB0", [playpoll.ASK, playpoll.ASK])])
        with open(self.log) as f:
            texts = [hfbench.parse_line(line).text for line in f.read().splitlines()]
        self.assertEqual(texts, ["MARK playpoll start 4 Hz 0.5 s", "MARK playpoll end sent=2 failed=0"])

    def test_ctrl_c_still_writes_the_end_mark(self):
        self.interrupt_at = 2
        rc, out = self.call(["HOST", "4", "0.5", "--log", self.log])
        self.assertEqual(rc, 1)
        self.assertIn("interrupted", out)
        with open(self.log) as f:
            self.assertEqual(hfbench.parse_line(f.read().splitlines()[-1]).text, "MARK playpoll end sent=1 failed=0")

    def test_ctrl_c_in_the_tail_wait_still_writes_the_end_mark(self):
        def fake(s):
            if s == playpoll.TAIL_S:
                raise KeyboardInterrupt

        out = io.StringIO()
        with mock.patch.object(playpoll, "TAIL_S", 1.0), contextlib.redirect_stdout(out), \
                contextlib.redirect_stderr(out):
            rc = playpoll.main(["HOST", "4", "0.25", "--log", self.log], sleep=fake)
        self.assertEqual(rc, 1)
        with open(self.log) as f:
            self.assertEqual(hfbench.parse_line(f.read().splitlines()[-1]).text, "MARK playpoll end sent=1 failed=0")

    def test_port_from_hfport_and_option(self):
        os.environ["HFPORT"] = "/dev/ttyACM0"
        self.call(["HOST", "4", "0.25", "--log", self.log])
        self.call(["HOST", "4", "0.25", "--log", self.log, "--port", "/dev/ttyUSB1"])
        self.assertEqual([m[2] for m in self.made], ["/dev/ttyACM0", "/dev/ttyUSB1"])

    def test_refuses_before_anything_is_sent(self):
        for argv in (["HOST", "5", "10"], ["HOST", "2", "601"], ["HOST", "2", "10", "--port", "ttyUSB0"]):
            with self.assertRaises(SystemExit, msg=argv):
                self.call(argv + ["--log", self.log])
        rc, out = self.call(["HOST", "2", "10", "--log", os.path.join(self.tmp, "nope")])
        self.assertEqual(rc, 1)
        self.assertIn("meshlog.py", out)
        self.assertEqual(self.made, [])
        with open(self.log) as f:
            self.assertEqual(f.read(), "")

    def test_a_mistyped_hfport_is_refused_too(self):
        os.environ["HFPORT"] = "ttyUSB0"
        with self.assertRaises(SystemExit):
            self.call(["HOST", "2", "10", "--log", self.log])
        self.assertEqual(self.made, [])

    def test_an_address_skips_the_lookup_and_a_name_shows_it(self):
        _, out = self.call(["192.0.2.5", "4", "0.25", "--log", self.log])
        self.assertEqual(self.made[0][:2], ("192.0.2.5", "192.0.2.5"))
        self.assertNotIn("->", out)
        _, out = self.call(["HOST", "4", "0.25", "--log", self.log])
        self.assertIn("HOST.local -> 192.0.2.2", out)

    def test_cannot_resolve_writes_no_mark(self):
        def unresolvable(host, host_ip=None, port=None):
            raise OSError("no such host")

        with mock.patch.object(hfbench, "wcb_sender", unresolvable):
            rc, out = self.call(["HOST", "4", "0.25", "--log", self.log])
        self.assertEqual(rc, 1)
        self.assertIn("cannot resolve HOST.local", out)
        with open(self.log) as f:
            self.assertEqual(f.read(), "")

    def test_a_malformed_name_cannot_resolve_either(self):
        # 'HOST.' becomes 'HOST..local'. getaddrinfo refuses that in its IDNA
        # step with a UnicodeError (a ValueError), not an OSError.
        asked = []

        def getaddrinfo(host, *a, **k):
            asked.append(host)
            return host.encode("idna")               # raises for the empty label

        with mock.patch.object(hfbench, "wcb_sender", REAL_WCB_SENDER), mock.patch("socket.getaddrinfo", getaddrinfo):
            rc, out = self.call(["HOST.", "4", "0.25", "--log", self.log])
        self.assertEqual(asked, ["HOST..local"])
        self.assertEqual(rc, 1)
        self.assertIn("cannot resolve HOST..local", out)
        with open(self.log) as f:
            self.assertEqual(f.read(), "")

    def test_a_failed_send_fails_the_run(self):
        def failing(host, host_ip=None, port=None):
            def send(c):
                return "URLError('down')"
            send.ip = "192.0.2.2"
            return send

        with mock.patch.object(hfbench, "wcb_sender", failing):
            rc, out = self.call(["HOST", "4", "0.25", "--log", self.log])
        self.assertEqual(rc, 1)
        self.assertIn("sent 1, failed 1, skipped 0", out)
        with open(self.log) as f:
            self.assertEqual(hfbench.parse_line(f.read().splitlines()[-1]).text, "MARK playpoll end sent=1 failed=1")


if __name__ == "__main__":
    unittest.main()
