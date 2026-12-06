#!/usr/bin/env python3
"""Tests for playreport.py: PlayInfo readings, the MCU lines, the restarts
with the command and the MCU lines beside each, segments and per-clip figures,
the ask and answer counts, gaps, poll windows, command reply times, the report
and main, from meshlog text only (any real network call fails the test). Run:
    python3 -B -m unittest discover -s tools/bench -p 'test_playreport.py'
"""
import contextlib
import io
import os
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hfbench  # noqa: E402
import playreport  # noqa: E402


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
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = tmp.name


LOG = """\
19:00:00.000 # connected
19:00:00.100 # MARK playpoll start 2 Hz 6 s
19:00:00.100 sent ;wHoloFan,#HLFXget_playinfo
19:00:00.400 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 3 5|
19:00:00.600 sent ;wHoloFan,#HLFXget_playinfo
19:00:00.900 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 4 5|
19:00:01.100 sent ;wHoloFan,#HLFXget_playinfo
19:00:01.400 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 0 5|
19:00:01.410 rece [TERM:16][mcu] mculog:play file.
19:00:01.600 sent ;wHoloFan,#HLFXget_playinfo
19:00:02.100 sent ;wHoloFan,#HLFXget_playinfo
19:00:02.150 rece [TERM:16][mcu] busy
19:00:02.600 sent ;wHoloFan,#HLFXget_playinfo
19:00:02.900 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 1 5|
19:00:03.000 sent ;wHoloFan,#HLFT07
19:00:03.100 sent ;wHoloFan,#HLFXget_playinfo
19:00:03.400 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 1 5|
19:00:03.600 sent ;wHoloFan,#HLFXget_playinfo
19:00:03.900 rece [TERM:16][mcu] 31 bytes: PlayInfo "07-Rings.bin" playing 0 15|
19:00:04.050 rece [TERM:16][mcu] mculog:play file.
19:00:04.100 sent ;wHoloFan,#HLFXget_playinfo
19:00:04.400 rece [TERM:16][mcu] 31 bytes: PlayInfo "07-Rings.bin" playing 1 15|
19:00:04.600 sent ;wHoloFan,#HLFXget_playinfo
19:00:04.900 rece [TERM:16][mcu] 40 bytes: PlayInfo "07-Rings.bin" playing 1 15|odd text|
19:00:05.000 rece [TERM:16][fan] busy: command dropped (1 total)
19:00:05.100 sent ;wHoloFan,#HLFXget_playinfo
19:00:05.400 rece [TERM:16][mcu] 31 bytes: PlayInfo "07-Rings.bin" playing 0 15|
19:00:05.600 sent ;wHoloFan,#HLFXget_playinfo
19:00:05.900 rece [TERM:16][mcu] 31 bytes: PlayInfo "07-Rings.bin" playing 1 15|
19:00:06.600 # MARK playpoll end sent=12 failed=0
"""


KILLED = """\
10:00:00.000 # MARK playpoll start 2 Hz 120 s
10:00:00.000 sent ;wHoloFan,#HLFXget_playinfo
10:00:00.300 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 1 5|
10:00:00.500 sent ;wHoloFan,#HLFXget_playinfo
10:00:00.800 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 2 5|
10:00:01.000 sent ;wHoloFan,#HLFXget_playinfo
10:00:01.300 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 3 5|
10:00:05.000 # MARK playpoll start 2 Hz 120 s
10:00:05.000 sent ;wHoloFan,#HLFXget_playinfo
10:00:05.300 rece [TERM:16][mcu] 31 bytes: PlayInfo "07-Rings.bin" playing 0 15|
10:00:05.500 sent ;wHoloFan,#HLFXget_playinfo
10:00:05.800 rece [TERM:16][mcu] busy
10:00:06.500 # MARK playpoll end sent=2 failed=0
"""


def analysed(text):
    e = hfbench.parse_log(text.splitlines())
    rd = playreport.readings(e)
    rs, loose = playreport.find_restarts(rd, e, playreport.mcu_lines(e))
    return e, rd, rs, loose


class RestartTest(Base):
    def setUp(self):
        super().setUp()
        self.e, self.rd, self.rs, self.loose = analysed(LOG)

    def test_readings_and_mcu_lines(self):
        self.assertEqual(len(self.rd), 10)
        self.assertEqual(self.rd[0][1:], ("04-Beeps.bin", "playing", 3, 5))
        self.assertEqual([(hfbench.fmt_clock(m.t, 2), m.text, m.in_reply) for m in playreport.mcu_lines(self.e)],
                         [("19:00:01.41", "mculog:play file.", False), ("19:00:04.05", "mculog:play file.", False),
                          ("19:00:04.90", "odd text", True)])

    def test_what_counts_as_an_mcu_line(self):
        e = hfbench.parse_log([
            "10:00:00.000 rece [TERM:16][mcu] UNPROMPTED: clip 04-Beeps.bin->07-Rings.bin",
            "10:00:00.100 rece [TERM:16][mcu] vt: |[0]> t 07-Rings.bin|",
            "10:00:00.200 rece [TERM:16][mcu] busy",
            "10:00:00.300 rece [TERM:16][mcu] refused over the mesh: v",
            "10:00:00.400 rece [TERM:16][mcu] 0 bytes: <no reply>",
            "10:00:00.500 rece [TERM:15][mcu] mculog:not the fan",
            '10:00:00.600 rece [TERM:16][mcu] 40 bytes: PlayInfo "07-Rings.bin" playing 1 15|mculog:play file.||',
            "10:00:00.700 rece [TERM:16][mcu] 29 bytes: setting on one 2 3 164 F-S12|stray|",
        ])
        self.assertEqual([(m.text, m.in_reply) for m in playreport.mcu_lines(e)],
                         [("UNPROMPTED: clip 04-Beeps.bin->07-Rings.bin", False)])

    def test_restarts(self):
        got = [(hfbench.fmt_clock(r.reading.t), r.kind, r.prev.name, r.prev.prog, r.reading.name, r.reading.prog,
                round(r.reading.t - r.prev.t, 2), r.cause, [m.text for m in r.mcu]) for r in self.rs]
        self.assertEqual(got, [
            ("19:00:01.4", "restart", "04-Beeps.bin", 4, "04-Beeps.bin", 0, 0.5, None, ["mculog:play file."]),
            ("19:00:03.9", "move", "04-Beeps.bin", 1, "07-Rings.bin", 0, 0.5, "#HLFT07", ["mculog:play file."]),
            ("19:00:05.4", "restart", "07-Rings.bin", 1, "07-Rings.bin", 0, 0.5, None, []),
        ])
        self.assertEqual([(m.text, m.in_reply) for m in self.loose], [("odd text", True)])

    def test_a_command_is_credited_with_one_restart_and_a_query_with_none(self):
        e, _, rs, _ = analysed("""\
10:00:00.000 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 1 2|
10:00:00.500 sent ;wHoloFan,#HLFT04
10:00:01.000 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 0 2|
10:00:01.200 sent ;wHoloFan,#HLFXget_setting
10:00:01.300 sent ;wHoloFan,#HLFS
10:00:02.000 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 1 2|
10:00:03.000 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 0 2|
""")
        self.assertEqual([r.cause for r in rs], ["#HLFT04", None])
        self.assertEqual(rs[0].cause_t, e[1].t)

    def test_a_loop_mode_command_is_not_credited(self):
        _, _, rs, _ = analysed('10:00:00.000 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 4 5|\n'
                               '10:00:00.200 sent ;wHoloFan,#HLFLA\n'
                               '10:00:00.500 rece [TERM:16][mcu] 31 bytes: PlayInfo "07-Rings.bin" playing 0 15|\n')
        self.assertEqual([(r.kind, r.cause) for r in rs], [("move", None)])

    def test_a_line_half_a_second_late_is_still_beside(self):
        _, _, rs, loose = analysed('10:00:00.000 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 4 5|\n'
                                   '10:00:00.500 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 0 5|\n'
                                   '10:00:00.900 rece [TERM:16][mcu] mculog:play file.\n')
        self.assertEqual([[m.text for m in r.mcu] for r in rs], [["mculog:play file."]])
        self.assertEqual(loose, [])

    def test_the_window_ends_hold_at_clock_times_float_sums_miss(self):
        # 16.001 - 15.501 and 16.001 - 13.001 come out a hair over 0.5 s and 3 s as floats
        _, _, rs, loose = analysed('18:12:15.001 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 4 5|\n'
                                   '18:12:15.501 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 0 5|\n'
                                   '18:12:16.001 rece [TERM:16][mcu] mculog:play file.\n')
        self.assertEqual(([[m.text for m in r.mcu] for r in rs], loose), ([["mculog:play file."]], []))
        _, _, rs, _ = analysed('18:12:13.001 sent ;wHoloFan,#HLFT04\n'
                               '18:12:15.501 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 4 5|\n'
                               '18:12:16.001 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 0 5|\n')
        self.assertEqual([r.cause for r in rs], ["#HLFT04"])

    def test_changes_clip(self):
        for p in ("#HLFT07", "#HLFG3", "#HLFN", "#HLFR", "#HLFXt 07-Rings.bin", "#HLFX t 07-Rings.bin", "#HLFXf"):
            self.assertTrue(playreport.changes_clip(p), p)
        for p in ("#HLFLA", "#HLFLO", "#HLFP", "#HLFXget_playinfo", "#HLFS", "#HLFXi", "#HLFXt"):
            self.assertFalse(playreport.changes_clip(p), p)

    def test_queries(self):
        for p in ("#HLFXget_playinfo", "#HLFXget_setting", "#HLFX get_setting", "#HLFXs", "#HLFXmd5 07-Rings.bin",
                  "#HLFS", "#HLFQ", "#HLFD", "#HLFI", "#HLZQ"):
            self.assertTrue(playreport.is_query(p), p)
        for p in ("#HLFT07", "#HLFXt 07-Rings.bin", "#HLFLO", "#HLFLA", "#HLFG", "#HLFP", "#HLFXi", "#HLFH0709"):
            self.assertFalse(playreport.is_query(p), p)

    def test_a_restart_across_midnight(self):
        _, _, rs, _ = analysed('23:59:59.800 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 4 5|\n'
                               '00:00:00.300 rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 0 5|\n')
        self.assertEqual(len(rs), 1)
        self.assertAlmostEqual(rs[0].reading.t - rs[0].prev.t, 0.5)

    def test_segments_and_clip_stats(self):
        segs = playreport.segments(self.rd, self.rs)
        self.assertEqual([(len(s), s[0].name) for s in segs],
                         [(2, "04-Beeps.bin"), (3, "04-Beeps.bin"), (3, "07-Rings.bin"), (2, "07-Rings.bin")])
        s = playreport.clip_stats(self.rd, self.rs)
        self.assertEqual(list(s), ["04-Beeps.bin", "07-Rings.bin"])
        self.assertEqual(s["04-Beeps.bin"], {"totals": [5], "states": ["playing"], "after_restart": [0],
                                             "steps": [1], "prog_per_s": 1.25, "plays": []})
        self.assertEqual((s["07-Rings.bin"]["prog_per_s"], s["07-Rings.bin"]["after_restart"]), (1.5, [0]))

    def test_a_segment_ends_at_a_change_of_state(self):
        _, rd, rs, _ = analysed("".join(
            f'10:00:0{t} rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" {state} {p} 5|\n'
            for t, state, p in ((0, "playing", 2), (1, "paused", 2), (2, "paused", 2), (3, "playing", 3))))
        self.assertEqual(rs, [])
        self.assertEqual([[r.state for r in s] for s in playreport.segments(rd, rs)],
                         [["playing"], ["paused", "paused"], ["playing"]])

    def test_an_answer_meshlog_logged_raw_still_counts(self):
        # meshlog writes 'raw <message>' for a message that is not JSON
        e, rd, _, _ = analysed('10:00:00.000 sent ;wHoloFan,#HLFXget_playinfo\n'
                               '10:00:00.300 raw [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 1 5|\n')
        self.assertEqual([r[1:] for r in rd], [("04-Beeps.bin", "playing", 1, 5)])
        self.assertEqual((playreport.ask_counts(e)["playinfo"], playreport.ask_counts(e)["none"]), (1, 0))

    def test_loop_one_plays_and_slow_detection(self):
        _, rd, rs, _ = analysed("".join(
            f'10:00:{t} rece [TERM:16][mcu] 31 bytes: PlayInfo "07-Rings.bin" playing {p} 15|\n'
            for t, p in (("00.000", 13), ("10.000", 0), ("20.000", 10), ("24.500", 0), ("35.000", 11),
                         ("39.000", 0))))
        self.assertEqual([round(p, 2) for p in playreport.clip_stats(rd, rs)["07-Rings.bin"]["plays"]], [14.5, 14.5])
        self.assertEqual(sum(r.reading.t - r.prev.t <= playreport.DETECT_S for r in rs), 0)


class CountTest(Base):
    def setUp(self):
        super().setUp()
        self.e, self.rd, self.rs, _ = analysed(LOG)

    def test_answer_kinds_and_counts(self):
        k = playreport.answer_kind
        self.assertEqual(k('[TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing 1 5|'), "playinfo")
        self.assertEqual([k("[TERM:16][mcu] 0 bytes: <no reply>"), k("[TERM:16][mcu] refused over the mesh: v"),
                          k("[TERM:16][mcu] busy")], ["other", "other", "busy"])
        for t in ("[TERM:16][mcu] mculog:play file.", "[TERM:16][fan] busy: command dropped (1 total)",
                  "[TERM:15][mcu] busy"):
            self.assertIsNone(k(t), t)
        self.assertEqual(playreport.ask_counts(self.e), {"asks": 12, "raw": 12, "playinfo": 10, "busy": 1,
                                                         "other": 0, "none": 1, "fan_busy": 1})

    def test_windows(self):
        clock = hfbench.fmt_clock
        self.assertEqual([(clock(a), clock(b), label) for a, b, label in playreport.windows(self.e)],
                         [("19:00:00.1", "19:00:06.6", "2 Hz 6 s")])
        head = hfbench.parse_log(LOG.splitlines()[:5])
        self.assertEqual([(clock(a), clock(b), label) for a, b, label in playreport.windows(head)],
                         [("19:00:00.1", "19:00:00.6", "2 Hz 6 s (no end mark)")])

    def test_a_run_with_no_end_mark_stops_at_the_next_start(self):
        # SIGKILL (or a playpoll from before the signal handlers) leaves no end
        # mark: the next run's asks and answers must not be added to it.
        e = hfbench.parse_log(KILLED.splitlines())
        clock = hfbench.fmt_clock
        self.assertEqual([(clock(a), clock(b), label) for a, b, label in playreport.windows(e)],
                         [("10:00:00.0", "10:00:01.3", "2 Hz 120 s (no end mark)"),
                          ("10:00:05.0", "10:00:06.5", "2 Hz 120 s")])
        text = "\n".join(playreport.report(KILLED.splitlines()))
        self.assertIn("10:00:00.0-10:00:01.3  2 Hz 120 s (no end mark): asks 3, PlayInfo 3, [mcu] busy 0, "
                      "other answers 0, no answer 0, [fan] busy 0, restarts 0", text)
        self.assertIn("10:00:05.0-10:00:06.5  2 Hz 120 s: asks 2, PlayInfo 1, [mcu] busy 1, other answers 0, "
                      "no answer 0, [fan] busy 0, restarts 1", text)

    def test_gaps(self):
        clock = hfbench.fmt_clock
        self.assertEqual([(clock(g.t), clock(g.end), g.asks, g.trailing) for g in playreport.gaps(self.e, self.rd)],
                         [("19:00:01.4", "19:00:02.9", 3, False)])
        e, rd, _, _ = analysed(LOG + "19:00:06.700 sent ;wHoloFan,#HLFXget_playinfo\n"
                                     "19:00:07.200 sent ;wHoloFan,#HLFXget_playinfo\n")
        g = playreport.gaps(e, rd)[-1]
        self.assertEqual((clock(g.t), clock(g.end), g.asks, g.trailing), ("19:00:05.9", "19:00:07.2", 2, True))

    @staticmethod
    def run_lines(start, rate, latencies, lost=(), seconds=None):
        """A playpoll run's lines: a start mark at 10:00:<start>, one ask per
        latency on the 1 / rate grid, and the answer to each ask not in lost
        that latency later."""
        def at(t):
            return f"10:00:{t:06.3f}"
        n = len(latencies)
        lines = [f"{at(start)} # MARK playpoll start {rate:g} Hz {seconds or n / rate:g} s"]
        for k, latency in enumerate(latencies):
            t = start + k / rate
            lines.append(f"{at(t)} sent ;wHoloFan,#HLFXget_playinfo")
            if k not in lost:
                lines.append(f'{at(t + latency)} rece [TERM:16][mcu] 31 bytes: PlayInfo "07-Rings.bin" playing {k} 15|')
        return lines

    @staticmethod
    def found(lines):
        e = hfbench.parse_log(lines)
        return [(hfbench.fmt_clock(g.t, 2), hfbench.fmt_clock(g.end, 2), g.asks, g.trailing)
                for g in playreport.gaps(e, playreport.readings(e))]

    def test_answer_jitter_at_4_hz_is_no_gap_and_a_lost_answer_is(self):
        # 0.22 s and 0.33 s answers put two asks between some neighbouring
        # answers, 0.36 s apart: no answer is lost, so no gap
        jitter = [0.22, 0.33] * 4
        self.assertEqual(self.found(self.run_lines(0, 4, jitter)), [])
        self.assertEqual(self.found(self.run_lines(0, 4, jitter, lost={3})),
                         [("10:00:00.72", "10:00:01.22", 2, False)])

    def test_a_fan_silent_from_the_start_of_a_run(self):
        self.assertEqual(self.found(self.run_lines(0, 2, [0.3] * 6, lost={0, 1, 2})),
                         [("10:00:00.00", "10:00:01.80", 4, False)])
        self.assertEqual(self.found(self.run_lines(0, 2, [0.3] * 6, lost=set(range(6)))),
                         [("10:00:00.00", "10:00:02.50", 6, True)])
        self.assertEqual(self.found(self.run_lines(0, 4, [0.3] * 4)), [])     # the first answer after the 2nd ask

    def test_each_run_keeps_its_own_ask_spacing(self):
        # a 2 Hz run, then a 4 Hz run whose second answer is lost: the 4 Hz
        # run's gap shows, and the pause between the runs is no gap
        lines = (self.run_lines(0, 2, [0.3] * 6) + ["10:00:03.000 # MARK playpoll end sent=6 failed=0"]
                 + self.run_lines(4, 4, [0.3] * 4, lost={1}) + ["10:00:05.500 # MARK playpoll end sent=4 failed=0"])
        self.assertEqual(self.found(lines), [("10:00:04.30", "10:00:04.80", 2, False)])

    def test_command_times(self):
        (c,) = playreport.command_times(self.e, self.rs)
        self.assertEqual((c.payload, c.group, round(c.mcu_s, 2), round(c.change_s, 2)), ("#HLFT07", "#HLFT", 1.05, 0.9))
        e = hfbench.parse_log("""\
10:00:00.000 sent ;wHoloFan,#HLFXt 07-Rings.bin
10:00:00.200 rece [TERM:16][mcu] 31 bytes: PlayInfo "04-Beeps.bin" playing 1 5|
10:00:00.450 rece [TERM:16][mcu] 18 bytes: mculog:play file.|
10:00:01.000 sent ;wHoloFan,#HLFLO
10:00:02.000 sent ;wHoloFan,#HLFT04
10:00:03.100 rece [TERM:16][mcu] mculog:play file.
10:00:04.000 sent ;wHoloFan,#HLFT07
10:00:09.500 rece [TERM:16][mcu] mculog:play file.
""".splitlines())
        self.assertEqual([(c.group, None if c.mcu_s is None else round(c.mcu_s, 2))
                          for c in playreport.command_times(e, [])],
                         [("#HLFXt", 0.45), ("#HLFLO", None), ("#HLFT", 1.1), ("#HLFT", None)])
        self.assertEqual((playreport.p95([0.1, 0.2, 0.3, 0.4, 1.0]), playreport.p95([1.05]), playreport.p95([])),
                         (1.0, 1.05, None))


class ReportTest(Base):
    def test_report(self):
        text = "\n".join(playreport.report(LOG.splitlines()))
        for want in (
            "19:00:00.1-19:00:06.6  2 Hz 6 s: asks 12, PlayInfo 10, [mcu] busy 1, other answers 0, no answer 1, "
            "[fan] busy 1, restarts 3",
            "19:00:00.4-19:00:00.9  04-Beeps.bin  playing  prog 3-4 of 5  (2 replies)",
            "19:00:05.4-19:00:05.9  07-Rings.bin  playing  prog 0-1 of 15  (2 replies)",
            "19:00:01.4  restart  04-Beeps.bin 4/5 -> 0/5  seen within 0.50 s  own  MCU: mculog:play file. (+0.01 s)",
            "19:00:03.9  move  04-Beeps.bin 1/5 -> 07-Rings.bin 0/15  seen within 0.50 s  after #HLFT07  "
            "MCU: mculog:play file. (+0.15 s)",
            "19:00:05.4  restart  07-Rings.bin 1/15 -> 0/15  seen within 0.50 s  own  MCU: none",
            "restarts 3: own 2 (with an MCU line beside: 1), after a command 1; seen within 0.6 s: 3 of 3",
            'MCU texts beside own restarts: "mculog:play file." x1',
            "19:00:04.9  odd text  (in a PlayInfo reply)",
            "order played: 04-Beeps.bin, 07-Rings.bin",
            "04-Beeps.bin: totals 5; states playing; prog after a restart 0; prog steps 1; prog per s 1.25; "
            "loop-one plays -",
            "19:00:01.4-19:00:02.9  1.50 s, 3 asks",
            "#HLFT: 1 sent; [mcu] line 1 (median 1.05 s, p95 1.05 s); PlayInfo change 1 (median 0.90 s, p95 0.90 s)",
            "asks: 12 PlayInfo asks, 12 raw lines; answers: PlayInfo 10, [mcu] busy 1, other 0; no answer 1; "
            "[fan] busy 1",
        ):
            self.assertIn(want, text)
        self.assertNotIn("meshlog outages", text)

    def test_an_empty_log(self):
        text = "\n".join(playreport.report([]))
        for title in ("playpoll windows", "PlayInfo timeline", "restarts", "MCU lines not beside a restart", "clips",
                      "gaps in the replies", "command to [mcu] reply"):
            self.assertIn(f"== {title} ==\nnone", text)
        self.assertTrue(text.endswith("== totals ==\nasks: 0 PlayInfo asks, 0 raw lines; answers: PlayInfo 0, "
                                      "[mcu] busy 0, other 0; no answer 0; [fan] busy 0"), text)

    def test_a_group_with_two_payloads_gets_a_row_each(self):
        text = "\n".join(playreport.report([
            "10:00:00.000 sent ;wHoloFan,#HLFT04",
            "10:00:00.400 rece [TERM:16][mcu] mculog:play file.",
            "10:00:05.000 sent ;wHoloFan,#HLFT07",
            "10:00:05.600 rece [TERM:16][mcu] mculog:play file.",
        ]))
        self.assertIn("#HLFT: 2 sent; [mcu] line 2 (median 0.50 s, p95 0.60 s); PlayInfo change 0", text)
        self.assertIn("  #HLFT04: 1 sent; [mcu] line 1 (median 0.40 s, p95 0.40 s); PlayInfo change 0", text)
        self.assertIn("  #HLFT07: 1 sent; [mcu] line 1 (median 0.60 s, p95 0.60 s); PlayInfo change 0", text)
        self.assertNotIn("  #HLFT07:", "\n".join(playreport.report(LOG.splitlines())))

    def test_since_and_until(self):
        text = "\n".join(playreport.report(LOG.splitlines(), since=hfbench.parse_clock("19:00:03")))
        self.assertIn("== playpoll windows ==\nnone", text)
        self.assertIn("restarts 2:", text)
        self.assertNotIn("19:00:01.4", text)
        text = "\n".join(playreport.report(LOG.splitlines(), until=hfbench.parse_clock("19:00:02")))
        self.assertIn("restarts 1:", text)

    def test_a_meshlog_outage_is_named(self):
        # lines are missing until meshlog is back: the span runs to '# connected'
        text = "\n".join(playreport.report(
            (LOG + "19:00:03.500 # ws error TimeoutError('timed out')\n19:00:03.700 # connected\n").splitlines()))
        self.assertIn("restarts 3 (meshlog outage inside)", text)
        self.assertIn("meshlog outages (lines in these spans are missing):\n  19:00:03.5 - 19:00:03.7  (1 ws errors)",
                      text)

    def test_a_run_that_starts_before_meshlog_is_back_is_marked(self):
        text = "\n".join(playreport.report(
            ("18:59:59.000 # ws error TimeoutError('timed out')\n"
             + LOG.replace("19:00:00.000 # connected", "19:00:00.200 # connected")).splitlines()))
        self.assertIn("restarts 3 (meshlog outage inside)", text)
        self.assertIn("  18:59:59.0 - 19:00:00.2  (1 ws errors)", text)

    def test_an_outage_meshlog_never_came_back_from_ends_at_its_last_error(self):
        text = "\n".join(playreport.report(
            (LOG + "19:00:07.000 # ws error OSError('down')\n19:00:09.000 # ws error OSError('down')\n").splitlines()))
        self.assertIn("  19:00:07.0 - 19:00:09.0  (2 ws errors)", text)

    def test_since_and_until_across_midnight(self):
        lines = [f'{t} rece [TERM:16][mcu] 30 bytes: PlayInfo "04-Beeps.bin" playing {p} 5|'
                 for t, p in (("23:59:50.000", 4), ("23:59:55.000", 0), ("23:59:59.800", 4), ("00:00:00.300", 0),
                              ("00:00:10.000", 4))]
        self.assertIn("restarts 2:", "\n".join(playreport.report(lines)))
        text = "\n".join(playreport.report(lines, since=hfbench.parse_clock("23:59:58"),
                                           until=hfbench.parse_clock("00:00:05")))
        self.assertIn("restarts 1:", text)
        self.assertIn("00:00:00.3  restart", text)
        self.assertNotIn("23:59:55", text)

    def test_main_lets_a_fault_in_the_report_raise(self):
        # only a bad time or file is 'error: ...'; a fault in the analysis keeps its traceback
        path = os.path.join(self.tmp, "mesh.log")
        with open(path, "w") as f:
            f.write(LOG)
        with mock.patch.object(playreport, "report", side_effect=ValueError("a fault")), \
                contextlib.redirect_stdout(io.StringIO()), self.assertRaises(ValueError):
            playreport.main([path])

    def test_main(self):
        path = os.path.join(self.tmp, "mesh.log")
        with open(path, "w") as f:
            f.write(LOG)
        for argv, rc_want, text_want in (([path], 0, "== restarts =="),
                                         ([os.path.join(self.tmp, "nope")], 1, "error:"),
                                         ([path, "--since", "25:00"], 1, "error:")):
            out = io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
                rc = playreport.main(argv)
            self.assertEqual(rc, rc_want, argv)
            self.assertIn(text_want, out.getvalue())


if __name__ == "__main__":
    unittest.main()
