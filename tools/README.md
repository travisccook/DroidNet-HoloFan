# Tools

Helpers for making clips, uploading them, and testing the HoloFan on a bench.
None of them is needed to build or flash the firmware. To make and load
clips day to day, use DroidNet Signal Booster (README.md, "Clips"); these
tools are for development and bench tests.

## How the bench tools reach the mesh

The mesh tools do not talk to the fan directly. They send WCB commands through
a DroidNet Pi: a Raspberry Pi with a WCB on its USB port (/dev/ttyUSB0 unless
you give another) that serves POST /api/wcb/command (port 80) and a read-only
serial WebSocket (port 8080). You name that Pi yourself; nothing defaults to a
particular machine:

    hfbench.py      --host <name.local> or $HFBENCH_HOST (or --host-ip A.B.C.D)
    ota_fan.sh      WCB_HOST=<name>          (without .local)
    meshlog.py, send.py, playpoll.py, probe.py, soak.py, wcbwatch.py
                    HOST as the first argument (without .local; they add it)
                    (playpoll.py also takes HOST.local or an IPv4 address,
                    and resolves it once)

    meshlog.py, hfbench.py, send.py, playpoll.py
                    --port P or $HFPORT: the WCB's port on the Pi when it
                    is not /dev/ttyUSB0 (GET /api/wcb/listeners lists it)
    probe.py, soak.py, wcbwatch.py
                    always /dev/ttyUSB0

hfbench.py refuses WCB setters (`?X,<value>`): only the read-only `?WDP,DUMP`
and `?BACKUP` pass. It also refuses whatever a WCB would read as a second
command: a line holding the chain delimiter `^`, CR, LF or another control
character, a `;` command other than `;w<node>,<payload>`, and a payload that
starts with `;` or `?`. This assumes the WCB's default command characters.
Changing a WCB's settings is left to you, by hand.

## Clips (tools/holofan_clip)

    clipgen.py          make test clips for any geometry (64x520x6 for the
                        Atom PRO), a stride probe, and inspect existing clips
                          clipgen.py clip --geom 64x520x6 --seconds 3 --video rings --audio tone:440 out.bin
                          clipgen.py inspect --geom 64x520x6 clip.bin
                          clipgen.py crc file.bin
    make_test_clip.py   a small black, silent 64x520x6 clip from a header
                        file: 30 frames (1.5 s) unless you ask for more. Fewer
                        are refused without --allow-unlisted, because the fan
                        never lists such a clip and only formatting the card
                        removes it (docs/HOW_IT_WORKS.md, section 4)
                          make_test_clip.py <ee37-header.bin> <out.bin> [frames] [--allow-unlisted]
    pipeline_sim.cpp    offline simulation of the upload path (lib/FanLogic)
                          c++ -std=c++17 -O2 -I lib/FanLogic -I lib/HolofanProtocol \
                            tools/holofan_clip/pipeline_sim.cpp lib/FanLogic/*.cpp \
                            lib/HolofanProtocol/*.cpp -o sim
                          ./sim <clip.bin> [mcu store ms per window]

## Upload and update (tools/bench)

    clip_put.py         upload a clip with the resumable session API (fan in
                        maintenance mode)
                          clip_put.py FILE http://holofan.local NAME
                          clip_put.py --abort http://holofan.local
    linkprobe.py        measure where an upload's time goes, on the fan as
                        it is: stages up to 800,000 bytes (below the point
                        where the fan creates a file), aborts, and reports
                        the rate, the fan's flash time, stalls and
                        retransmitted bytes from the sending socket (macOS
                        or Linux). Like any upload it overwrites the spare
                        firmware slot.
                          linkprobe.py http://holofan.local [--csv FILE]
    ota_fan.sh          put the fan in maintenance mode through a WCB, then
                        POST a new app image, retrying
                          WCB_HOST=<pi> [FAN=<fan-ip>] tools/bench/ota_fan.sh [image]
                        It warns when the command could not be sent, and
                        stops with OTA-FAILED when the fan's /api/info does
                        not answer within about a minute.

## Bench measurements (tools/bench)

    meshlog.py          log every line a WCB prints, with timestamps
                          meshlog.py HOST LOGFILE
    hfbench.py          send / run-until / query / mark / summary over that log
                          hfbench.py send '#HLFS' --host <pi.local>
                          hfbench.py summary LOGFILE
    playpoll.py         ask the fan what plays (#HLFXget_playinfo) RATE times
                        a second for SECONDS (at most 4 and 600), with
                        "playpoll start" / "playpoll end" marks in the log
                          playpoll.py HOST RATE SECONDS [--port P] [--log FILE]
    playreport.py       read a meshlog log: PlayInfo timeline, restarts and
                        the MCU lines beside them, gaps in the replies, busy
                        counts, command to [mcu] reply times
                          playreport.py LOGFILE [--since HH:MM:SS] [--until HH:MM:SS]
    send.py             fire-and-forget WCB commands
                          send.py HOST cmd [cmd ...]
    wcbwatch.py         send commands and watch the WCB's lines
                          wcbwatch.py HOST SECONDS_PER_CMD cmd [cmd ...]
    probe.py            count answers to a broadcast query and a unicast probe
                          probe.py HOST ROUNDS GAP_S LOGFILE LABEL
    soak.py             long liveness test (RTERM answers, longest silence)
                          soak.py HOST SECONDS GAP LOGFILE LABEL
    silences.py         find silences in a phone recording of the fan
                          silences.py RECORDING [--start HH:MM:SS]
    av_offset.py        audio/video offset from a phone video of the sync clip
                          av_offset.py VIDEO

playpoll.py and playreport.py have not yet been used on a fan.

send.py exits with an error when a command could not be sent, and probe.py
counts such commands; both go on with the rest. clip_put.py refuses --pre
outside 20..574 and --chunk below 1 before it contacts the fan.

meshlog.py and wcbwatch.py need the `websockets` package. silences.py needs
ffmpeg (or afconvert on macOS); av_offset.py needs ffmpeg, numpy and scipy.

## UART bridge (tools/holofan_uart_bridge)

holofan_uart_bridge.ino turns a SparkFun RedBoard Artemis into a 3.3 V
USB-serial passthrough for the fan's header. Any 3.3 V USB-serial adapter
does the same job (README.md, "Connecting the fan").

## Private-data check (tools/check_private.py)

    tools/install_hooks.sh                    once per clone: git then runs the
                                              check before every commit
    python3 tools/check_private.py            the whole repository
    python3 tools/check_private.py --staged   what is staged (what the hook runs)

tools/githooks/pre-commit is the hook; install_hooks.sh points git's
core.hooksPath at that directory.

## Tests

    python3 -B -m unittest discover -s tools/bench -p 'test_*.py'
    python3 -B -m unittest discover -s tools/holofan_clip -p 'test_*.py'
    python3 -B -m unittest discover -s tools -p 'test_check_private.py'

The test_av_offset and test_silences suites need the same programs. The
SW130 tests in test_clipgen.py run only if a vendor clip is at
~/Downloads/SW130.BIN and are skipped otherwise.
