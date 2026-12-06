#!/usr/bin/env python3
"""Tests for playreport.py: PlayInfo readings, the MCU lines, the restarts
with the command and the MCU lines beside each, segments and per-clip figures,
from meshlog text only (any real network call fails the test). Run:
    python3 -B -m unittest discover -s tools/bench -p 'test_playreport.py'
"""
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
        self.assertEqual([(hfbench.fmt_clock(l.t, 2), l.text, l.in_reply) for l in playreport.mcu_lines(self.e)],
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
        self.assertEqual([(l.text, l.in_reply) for l in playreport.mcu_lines(e)],
                         [("UNPROMPTED: clip 04-Beeps.bin->07-Rings.bin", False)])

    def test_restarts(self):
        got = [(hfbench.fmt_clock(r.reading.t), r.kind, r.prev.name, r.prev.prog, r.reading.name, r.reading.prog,
                round(r.reading.t - r.prev.t, 2), r.cause, [l.text for l in r.mcu]) for r in self.rs]
        self.assertEqual(got, [
            ("19:00:01.4", "restart", "04-Beeps.bin", 4, "04-Beeps.bin", 0, 0.5, None, ["mculog:play file."]),
            ("19:00:03.9", "move", "04-Beeps.bin", 1, "07-Rings.bin", 0, 0.5, "#HLFT07", ["mculog:play file."]),
            ("19:00:05.4", "restart", "07-Rings.bin", 1, "07-Rings.bin", 0, 0.5, None, []),
        ])
        self.assertEqual([(l.text, l.in_reply) for l in self.loose], [("odd text", True)])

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
        self.assertEqual([[l.text for l in r.mcu] for r in rs], [["mculog:play file."]])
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

    def test_loop_one_plays_and_slow_detection(self):
        _, rd, rs, _ = analysed("".join(
            f'10:00:{t} rece [TERM:16][mcu] 31 bytes: PlayInfo "07-Rings.bin" playing {p} 15|\n'
            for t, p in (("00.000", 13), ("10.000", 0), ("20.000", 10), ("24.500", 0), ("35.000", 11),
                         ("39.000", 0))))
        self.assertEqual([round(p, 2) for p in playreport.clip_stats(rd, rs)["07-Rings.bin"]["plays"]], [14.5, 14.5])
        self.assertEqual(sum(r.reading.t - r.prev.t <= playreport.DETECT_S for r in rs), 0)


if __name__ == "__main__":
    unittest.main()
