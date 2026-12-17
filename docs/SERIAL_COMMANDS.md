# HoloFan command reference (#HL over the WCB mesh)

The HoloFan and the HoloLifter are both nodes on the droid's WCB ESP-NOW mesh,
and a droid controller reaches them through any WCB. This page covers the
HoloFan (node 16), the #HLZ node commands both nodes share, and the fan's
UART console; the lift's own commands are documented in DroidNet-HoloLifter.

## Overview

    Prefix          #HL (HashTag HoloLifter)
    Transport       WCB ESP-NOW mesh (ETM, CRC on), via any WCB serial port
    Terminator      \r on the controller's serial line (the WCB strips it)
    Encoding        ASCII, case-sensitive (#HLU, not #hlu)
    Nodes           HoloLifter  default id 15, alias "HoloLifter"
                    HoloFan     default id 16, alias "HoloFan"

## Addressing a node from a droid controller

Write a WCB command on any WCB serial port:

    ;wHoloLifter,#HLG5000\r     by alias (the node's WDP device name)
    ;w15,#HLG5000\r             by node id

The WCB unicasts the text after the comma to that node with ETM (ACK and
retry). Both forms work once the WCB has heard the node's WDP advert (a few
seconds after the node boots).

## Replies: only queries answer

Action commands (move, stop, set speed, relay, play, ...) never reply, not
even on error. Query replies are BROADCAST on the mesh as plain text, so any
reader can see them: every WCB writes the line to each of its serial ports
that has broadcast output on (?BCAST,OUT,S<n>,ON on the WCB; S0 is its USB,
which is how DroidNet reads them). Ports owned by an HCR, Maestro, MP3 or
DFPlayer are skipped by the WCB.

    controller -> WCB1:            ;wHoloLifter,#HLQ\r
    HoloLifter -> all WCBs:        #HL:STATUS state=IDLE pos=0 ...
    each WCB -> its BCAST-out ports: #HL:STATUS state=IDLE pos=0 ...\r

Replies are on by default; #HLZP0 silences them, #HLZP1 turns them back on.
A reply is sent once (best effort, never retried); if it is lost, ask again.
Each WCB still ACKs the broadcast frame, which the node simply ignores.
Replies never start with { and never contain ^ (both are special to WCBs).

## HoloLifter commands (node 15)

The lift's commands, including the fan relay #HLF1 / #HLF0, are documented in
DroidNet-HoloLifter: https://github.com/travisccook/DroidNet-HoloLifter/blob/main/docs/SERIAL_COMMANDS.md

## HoloFan commands (node 16)

Provided by the HoloFan's own firmware (firmware/holofan). The fan
answers only while it is powered (HoloLifter relay on) and on the mesh.

Since 0.9.19 a command must be the whole line: trailing text, signs, spaces
or extra digits make it unknown (#HLFV02, #HLFV3x, #HLFPx, #HLFW10 are
ignored; #HLFG<n> takes 1-3 digits). After a clip listing longer than 1 KB,
or one still printing at 1.5 s, the fan waits for the MCU to go quiet (up
to 3 s more) before it sends the next line. Clip names in the console lines
mirrored to the mesh show spaces, ^ and non-ASCII bytes as ?, as name= in
#HLFS does. A raw #HLFX or console "mcu" line over 95 characters or with
more than three arguments is refused. During #HLFE / #HLFJ the console's
"mesh ..." saves are refused too. (All host-tested; not yet tried on a fan.)

Playback (silent):

    #HLFG<n>        play the nth clip on the card (1-based, the order of
                    #HLFD and of the MCU's listing; n 1-999). The fan reads
                    the MCU's full card listing each time, so any n the card
                    has works (HoloFan 0.9.27, host-tested; not yet tried on
                    a fan; up to 0.9.22 only the first 32). n past the
                    card's clips: nothing plays, #HLFS err=badindex. No
                    answer to the listing at all (a silent MCU, or an empty
                    card if the MCU then prints nothing: untried):
                    err=timeout (up to 0.9.22 an empty card gave badindex)
    #HLFT<NN>       play by slot (HoloFan 0.9.3): the first clip on the card
                    whose name starts with NN- or NN_ (NN 0-99, one or two
                    digits, e.g. #HLFT03 or #HLFT3). The fan reads the MCU's
                    full card listing each time.
                    No such clip: nothing plays, #HLFS err=noslot
                    #HLFG reads the listing once more when the first read
                    lacks the clip (an "s" reply may go on after a pause)
                    or does not begin at the card's first clip (below);
                    #HLFT when the first read lacks the clip, or, when that
                    read does not count, has it only as its first clip name
                    or in a last line a pause cut short. The fan lets the
                    first listing finish (1 s of quiet, at most 3 s), then
                    reads it again with 1 s instead of 350 ms of quiet as
                    its end. So noslot and badindex come about 2.35 s plus
                    two listings' read time after the command (about 2 s
                    plus one listing's time later than a clip that plays),
                    plus the get_playinfo asked first when one is (below):
                    at least 1.6 s more when the MCU does not answer it (its
                    300 ms, at least 300 ms of quiet after it, then the 1 s
                    wait). An MCU still printing when that 3 s ends gets no
                    second "s" (noslot / badindex). Each read sees the
                    names the MCU prints within about 4.5 s of its "s":
                    about 100 KB at the link's 230400 baud, but how fast
                    the MCU lists a large card is not measured.
                    A read ends at 350 ms (the second at 1 s) of quiet,
                    which may be a pause inside the listing, even inside a
                    line; the rest of it then comes first in the next read,
                    which would count places from a clip further down. So a
                    place (#HLFG's nth, idx=) counts only from a read that
                    begins at the card's first clip: one that starts after
                    the MCU has answered get_playinfo or get_setting, with
                    nothing from it since (not the get_playinfo #HLFG and
                    #HLFT ask first, below; the bytes the read itself finds
                    waiting and drops before its "s" count too; the answer
                    is taken to mean that it has printed what came before:
                    untried), or whose first clip is the one such a read
                    began with. After a first read that started so and
                    ended at a line end before any clip, the second read
                    counts if the wait before it read no clip name and
                    ended at a line end, and its own drain dropped nothing;
                    a clip name that wait read is the card's first, and the
                    second read counts only if it begins with it. When
                    neither read counts, #HLFG plays nothing (badindex) and
                    #HLFT plays the clip it found by its slot, as up to
                    0.9.22, with idx=0. A clip #HLFT's first read found on
                    a whole line plays at once even when that read does not
                    count, with idx=0 until a later listing read finds it
                    (#HLFC, the refresh at the end of an upload). With two
                    clips on one slot (DroidNet's clip library gives each
                    slot one clip; files put on the card some other way may
                    share one), such a #HLFT may play either of them. A
                    pause of up to about 1.35 s is let finish before the
                    second read; after a longer one, or a second pause, the
                    second read too may begin with the rest, and #HLFG
                    gives badindex rather than another clip.
                    A listing read right after another one of the fan's,
                    with no answer from the MCU between (#HLFC then #HLFG
                    in one go, a command queued behind the refresh at READY
                    or at the end of an upload), first asks get_playinfo.
                    An answer lifts only the wait: the "s" follows at once,
                    and the read counts as above, only if its first clip is
                    the card's first clip as the fan knows it. An MCU that
                    answers only once it has printed what came before
                    (untried) gives such a read, so the clip starts about
                    as soon as in 0.9.22; one that answers during a pause
                    in its listing and prints the rest after it gets from
                    #HLFG the clip asked for (after a second read) or
                    badindex, never another clip. With no first clip known
                    (after an upload whose refresh got no answer, or a
                    READY read that held no whole clip name), no read
                    counts until one after the PlayInfo poll: #HLFG gives
                    badindex, and #HLFT plays its clip with idx=0. Only
                    when the MCU does not answer does the read wait for 1 s
                    of quiet first (at most 3 s: an MCU still printing then
                    gets no "s", err=timeout, and the next command asks and
                    waits again). After the PlayInfo poll it goes at once.
                    A clip found by a first read that begins at the card's
                    first clip plays at once, as in 0.9.22, even if that
                    read ended at a pause: an MCU still printing may then
                    drop the "t" (nothing plays, err=none). (HoloFan
                    0.9.27, host-tested; not yet tried on a fan; whether
                    the MCU ever pauses inside its listing is untried)
    #HLFP           pause
    #HLFN / #HLFR   next / previous
    #HLFB<1-3>      brightness
    #HLFV<1-3>      volume. The MCU comes up at volume 3 after every power
                    cycle; since 0.9.24 the fan sets 1 as soon as the MCU
                    answers, again after NOMCU and when the MCU restarts by
                    itself (host-tested; not yet tried on a fan). A volume
                    sent here holds until the fan's next power-up or ESP
                    restart. 2 and 3 work, with a warning to the WCB that
                    sent the command: "[fan] volume 3: the picture may skip
                    while sound plays (the supply dips); volume 1 is clean".
                    A volume set by the IR remote or the phone app is
                    reported (UNPROMPTED) and left alone. #HLFU only undoes
                    a #HLFM
    #HLFL<O|A>      loop one / all. Since 0.9.26 the fan sets loop one at
                    every power-up (the MCU itself starts in loop all), so
                    each clip repeats until another is played; #HLFLA
                    lasts until the fan's next power-up
    #HLFW<1|0>      panel switcher on / off
    #HLFC           re-read the clip list from the SD card
    #HLFA<0|1>      Bluetooth off / on (0.9.9; saved; OFF is the default). The
                    fan's LED/SD controller drives a Bluetooth audio chip
                    that pairs with nearby speakers by itself (vendor: "The
                    Atom automatically pairs with the nearest available
                    Bluetooth device"); a droid on the mesh needs none of it. The fan
                    switches it to the saved choice at every connect, every
                    30 s settings read and after clip uploads, reads it back,
                    and reports a change behind its back ("[mcu] UNPROMPTED:
                    ble off->on (switched off)") or a controller that will
                    not switch (once). Raw #HLFX c / d are undone within 30 s:
                    use #HLFA. CAUTION: the speaker is in the stationary
                    body, so Bluetooth may be how the audio reaches it; if
                    the fan is silent with Bluetooth off, send #HLFA1

Clip lists (HoloFan 0.9.22, run on a fan; section "Clip lists" below):

    #HLFH<EE><SS><FFFF>...  play a list of slots, round and round, timed
                    by the fan from each clip's frame count; [list] lines
                    answer
    #HLFF           stop the list; the clip playing keeps looping
    #HLFI           what the list is doing: one [list] line back

Queries (reply, from the fan's cached state; never waits on the MCU):

    #HLFS -> #HL:FAN st=<READY|NOMCU> idx=.. name=.. play=.. prog=.. total=.. br=.. vol=.. loop=.. sw=.. err=.. list=..
             st     READY, or NOMCU when the LED/SD MCU does not answer (playback
                    commands are then dropped; the fan keeps retrying every 10 s)
             idx    the clip's place in the card listing (1-based), as the
                    last listing read that found it gave it: the catalog
                    refresh (READY, #HLFC, the end of an upload), #HLFG,
                    #HLFT. 0 when no such read has found the clip playing
                    since it started (loop all moving on, #HLFN / #HLFR, a
                    clip list's change; #HLFC finds it), when the read
                    that found it did not begin at the card's first clip
                    (#HLFT above), or when it is not on the card. HoloFan
                    0.9.27 (host-tested; not yet tried on a fan): no clip
                    names are kept on the fan; up to 0.9.22 idx followed
                    every clip among the first 32
             name   clip name (first 24 chars), - if none
             play   ing (playing), idle, or ? (unknown)
             prog / total   playback progress as the MCU reports it
             br / vol       1-3 (0 = not known yet)
             loop   all | one
             sw     on | off | ? (the MCU never reports it; known once set)
             err    result of the last action: none, nomcu, badindex,
                    noslot, badlevel, badname, txfail, timeout, nouart (UART1
                    to the MCU never came up)
             list   <p>/<n> while a clip list plays: the entry playing and
                    the list's entries; - otherwise, also while a list
                    waits or starts (HoloFan 0.9.22; on a fan list=2/2 and
                    list=-; the waiting and starting cases untried)
    #HLFD -> #HL:FANDCIM n=<count> 1=<name> 2=<name> ...
             n is the number of clips the last catalog refresh (READY,
             #HLFC, the end of an upload) read on the card; the names that
             do not fit one mesh command (187 chars) are left off the end.
             HoloFan 0.9.27 (host-tested; not yet tried on a fan): n has no
             cap (up to 0.9.26 it stopped at 32). The refresh reads the
             names the MCU prints within about 4.5 s, as #HLFT, and ends
             at 350 ms of quiet, as in 0.9.22: should the MCU pause longer
             than that partway through its listing (whether it ever does
             is untried), n and the boot line's clip count hold only the
             names before the pause, and a clip after it shows idx=0
             (until #HLFG or #HLFT plays it). The rest of that listing
             still comes, and the next listing read would count it from
             1: it asks get_playinfo first (#HLFG, #HLFT), or waits for
             1 s of quiet when that gets no answer, and the place check
             under #HLFG refuses what it still counts wrong. After a
             listing over 1 KB the refresh waits for 1 s of quiet; if
             the MCU still prints 3 s on, the next listing read treats
             that listing as still owed. #HLFC and the refresh at the
             end of an upload ask get_playinfo first, and once more if
             it gets no answer (unless the MCU has answered since the
             fan's last listing read, with nothing from it since), so
             their read begins at the card's first clip (if the MCU
             answers only once it has printed what came before:
             untried). One whose read does not (the MCU answered
             neither, and the rest of an earlier listing came first)
             keeps n= and the names from before, with #HLFS
             err=timeout and idx=0; one that sends no "s" because the
             MCU is still printing 3 s on keeps them too, with
             err=timeout

Diagnostics (bench):

    #HLFQ -> #HL:FANDIAG st=.. rxb=.. tx=.. tries=.. ans=.. rx5=.. sync18=.. rst=.. chg=.. v0=.. txp=.. bod=.. hwm=.. last=..
             MCU link counters: rxb bytes from the MCU (0 = it never
             answered), tx lines sent, tries get_setting attempts, rst the
             ESP's last reset reason (1 power-on, 3 software, 9 brownout),
             chg the changes nobody commanded (0.9.8, see below), v0 the
             volume the MCU reported at the first connect (0.9.8; 0 = not
             read), txp the mesh TX power in dBm (0.9.10; 8 = the
             default), bod <ridden>/<ms> (HoloFan 0.9.30, not yet
             tried on a fan): the brownouts ridden out since boot and the
             longest of them in ms (docs/HOW_IT_WORKS.md section 7), hwm
             <mcu>/<mesh>: the stack high-water marks of
             the MCU task and the mesh task, in bytes (the least free
             stack each has had since boot, read once a second; HoloFan
             0.9.22; on a fan 1736/2088, before and after lists; it can
             cut up to 14 characters off the end of a long last=), last
             the last bytes received
    Unsolicited RTERM lines (0.9.8), sent to the WCB that last sent an
             #HLF/#HLZ command:
             "[fan] MCU at connect: ble on, loop all, br 2, vol 3, angle
             164; playing <clip> <progress>/<total>; rst=1" once
             after each ESP boot, at the first command (an OTA or ESP
             reset does not power-cycle the MCU; a relay cycle does).
             "; rst=N", this boot's ESP reset reason as #HLFQ gives it,
             is new in 0.9.21 (on a fan in 0.9.22: rst=3 after an OTA,
             rst=1 after a power-up); it ends the "[fan] MCU first
             settings (read late): ..." line too
             "[fan] restarted (rst=9)" (HoloFan 0.9.21; on a fan in 0.9.22:
             rst=9 twice, after brownouts, and nothing after a 5 s power
             cut; the other cases untried): sent by itself, without a
             command, as soon as the mesh is up after a boot that followed
             a restart, to the WCB that last sent the fan a command before
             it. rst is the ESP's reset reason: 1 power-on reset of the ESP
             alone (RAM kept through a short supply dip), 3 software, 4
             crash, 5-7 watchdog, 9 brownout. ", in maintenance" is added
             when the restart came in maintenance mode, which the restart
             ends. HoloFan 0.9.30 (not yet tried on a fan): ", brownout
             too long" or ", brownout storm" comes before it when the fan
             restarted itself because the supply stayed under the brownout
             level for 50 ms or dipped 20 times (or for 200 ms) within 1 s:
             "[fan] restarted (rst=9), brownout storm, in maintenance".
             A plain "(rst=9)" since 0.9.30 is a dip during a flash write,
             or one before the ride-through started at boot "[fan] restarted after an OTA or restart (rst=3)"
             instead when the fan restarted itself: the reboot that ends an
             OTA, a rollback, the console's "mesh restart", or a #HLFY
             radio that did not come back. Nothing is sent after a real
             power-up (RAM lost), or while no WCB has sent the fan a
             command since its last real power-up
             "[mcu] UNPROMPTED: vol 2->3", "loop one->all",
             "ble on->off", "br ..", "angle ..", "clip A->B" (loop one),
             "after NOMCU: ..": the MCU changed without a command of ours
             (seen by the 30 s settings read or the play poll); not counted:
             changes right after a clip lease, reported as "[mcu] after a
             clip lease: ...; restored ..." (docs/MAINTENANCE_API.md, dark).
             Raised while off the mesh (maintenance): "[mcu] while off the
             mesh: UNPROMPTED: ..." / "... after a clip lease: ..." at the
             first command back. A raw #HLFX line that can change the MCU
             makes the next read a new baseline (no report)
             "[mcu] mculog:...": what the MCU prints by itself (0.9.2)
             "[fan] brownout ridden (n=3, ms=2, total=17)" (HoloFan 0.9.30,
             not yet tried on a fan): the ESP rode out n brownouts (dips
             under the detector's 2.51 V) since the last such line, the
             longest lasting ms milliseconds (1 ms steps; it includes the
             1 ms look that found it over), total since boot. At most one
             line every 10 s, so a burst of dips is one line; ", in
             maintenance" when one came in maintenance mode, where the
             line waits until the fan is back on the mesh and has a
             command. The console shows "[fan] brownout for <ms> ms:
             restarting" or "[fan] brownout storm: restarting" right
             before a restart the fan chose
    #HLFX<cmd> [args]   one raw line to the MCU; its reply comes back as an
             RTERM line ([TERM:16][mcu] ...). Over the mesh only read and
             playback commands pass (never v, u, w or y). 0.9.19 (not
             yet tried on a fan): a ^ in the reply is shown as \x5e, and
             a line that is too long or has a fourth argument gets
             "[mcu] refused ..." instead of being cut short. HoloFan
             0.9.22 (not yet tried on a fan): a line that may change
             something (anything but get_setting, get_playinfo, s and
             md5) ends a clip list first (why=#HLFX); a query leaves it
             running and waits until it fits before the list's next
             change
    #HLFY<r><s>     bench test (HoloFan 0.9.4): volume 3 for s
             seconds (10-300) with the ESP's radio on (r=1), fully off
             (r=0: ESP-NOW and Wi-Fi stopped, no receive or transmit
             current) or receiving only (r=2, 0.9.6: the node sends
             nothing, the radio still receives; unicast frames sent to
             the fan meanwhile are still ACKed on air and counted). With
             r=0/2 the fan leaves the mesh before the volume step (0.9.6)
             and is off it for s seconds; then the old volume and the
             radio come back. Each volume is read back from the MCU
             (0.9.5: up to 3 get_setting tries; 0.9.7: after the MCU has
             settled): the hold starts only once the MCU reports 3 (else
             "[test] STOPPED"), and the radio comes back once it reports
             the old volume, and in any case 25 s after the restore
             starts (the firmware's LOUD_RESTORE_MAX_MS; that limit is
             untested on a fan).
             RTERM lines (to the WCB that sent #HLFY; held while the
             radio is off, sent after it is back): "[test] <n>: volume 3
             for ...", "[mcu] volume 3 requested, MCU reports 3" and a
             timed "[mcu] vt: ..." trace of that exchange, the same for
             the restore, then "[test] ... no reset; volume 2 again (read
             back)". "RESTORE FAILED", "HOLD INTERRUPTED" or "NOTE:
             #HLFE/#HLFJ had the brownout reset off" lines need a look.
             No closing line: the ESP reset. Since 0.9.6 the test's phase
             and time are kept in RAM that survives a software reset (the
             brownout handler is one), and the first #HLF/#HLZ command
             after the reboot gets "[test] RESET during #HLFY<param>
             (test n): phase <PRE|QUIET|STEP|HOLD|RESTORE|REJOIN>, x s
             into the hold, y s into the test; rst=<reason>". Refused
             when the MCU is not READY, off the mesh, or while a test
             runs; maintenance is refused while a test runs
    #HLFE<lo><hi><s>  sag meter (0.9.6): the ESP's brownout comparator
             watches its own supply for s seconds (10-300), its threshold
             stepping through levels lo..hi 25 ms at a time (0.9.7: in a
             pseudo-random order): 3 = 3.10 V, 4 = 2.92, 5 = 2.76,
             6 = 2.64, 7 = 2.51 V (Espressif's estimates; chip-to-chip
             spread unknown; level 2 refused since 0.9.7). A 1 ms poll
             reads the comparator's latched event. Report at the end:
             "[sag] <s> s, ms crossed/watched: L3(3.10V)=a/b ...; det n"
             and timeline lines "[sag] s 0-99: --4-5--..." (one character
             per second: the deepest level crossed in it, '-' none).
             While it runs there is NO brownout reset (flash close and RF
             power-down are off too); a restart puts 2.51 V back first
             (0.9.7: shutdown handler and panic-handler wrapper). Level
             7 counts would-be brownouts. #HLZ saves and maintenance are
             refused meanwhile. Run it longer than any #HLFY r=0/2 it
             covers, so its report is not held behind the radio
    #HLFO<dd>       mesh TX power (0.9.10; saved): dd dBm, two digits, 02-20;
             00 = the default, 8 dBm (0.9.13; 20 before). Used whenever
             the fan is on the mesh, from the next transmission. Reply: "[mesh] TX power <dd>
             dBm saved (maintenance always uses 20); the radio is at <x>
             dBm", x read back from the radio (it gave back the 8.00 it was
             set to on 2026-10-13, although Espressif documents steps of 2,
             5, 7, 8.5, 11, 13, 14, 15, 16.5, 18 and 20 dBm, the one at or
             under dd). Maintenance mode (Wi-Fi: uploads, OTA) always transmits at
             20 dBm, and since 0.9.12 the fan plays at volume 1 meanwhile
             (docs/MAINTENANCE_API.md). A power too low for the WCBs to
             hear the fan (missing replies, OFFLINE lines) does not lock it
             out: it still hears them, so #HLFO20 puts full power back.
             Refused during #HLFE/#HLFJ and #HLFY
    #HLFK<ss>       bench (0.9.8): mesh heartbeat every ss seconds (02-25;
             00 = the normal 10 s; back to 10 s at the next boot). WCBs
             mark a node OFFLINE after ~55 s without one (configurable per
             WCB; 33 s seen), so one lost beat must still fit. To tell
             whether something follows the fan's own transmissions
    #HLFJ<lo><hi><dBm>  TX dip probe (0.9.7): at TX power dBm (02-20, two
             digits; restored afterwards), for each level lo..hi, 20
             probe frames (250 zero bytes to the WCB group MAC: one burst
             each, no ACK, rejected by every WCB), each with an equal idle
             window before it. Report "[probe] <dBm> dBm, 20 frames/level,
             crossed (idle): L3(3.10V)=x (y) ...": how many bursts dipped
             the ESP's supply under each level, and the background. About
             2 s per level; no brownout reset meanwhile (as #HLFE).
             Refused while another instrument runs or the radio is off

Pacing (0.9.7): the fan lets the LED/SD MCU settle after every action
(until it has been quiet 300 ms, at most 3 s): the MCU drops or misreads a
line that arrives while it is busy (a get_setting 4 ms after "m" ran as
"e", previous clip). One action therefore takes 0.3-1 s (#HLFT about
1 s); up to 8 wait in a queue and more are dropped. Send at most about 3
actions a second and one #HLFT a second.

Query replies are mesh broadcasts: no ACK and no retry. From inside a droid's
dome many of them never reach a WCB in the body (about 85% were lost in one
test), and
the fan's BOOT announces are broadcasts too, so a missing reply or a missing
"came ONLINE" line does not mean the fan is down. RTERM lines are unicast and
arrive: #HLFXget_setting is a reliable liveness check.

Fan power is NOT a fan command: the HoloLifter's relay (#HLF1 / #HLF0 to
node 15) is the only way to power the fan. The fan ignores #HLF1 / #HLF0.

The fan's console is UART0 on its programming header (115200): the same
`mesh ...` commands as the HoloLifter's USB console, plus `hl <#HL...>` and
`help` (firmware/holofan/README.md). Maintenance mode (#HLZX):
docs/MAINTENANCE_API.md.

## Clip lists: #HLFH, #HLFF, #HLFI (HoloFan 0.9.22)

HoloFan 0.9.22. On a fan in the owner's droid (2026-12-14;
firmware/holofan/README.md, "0.9.22 on a fan"): lists of 2, 8 and 9 clips
ran 72 changes, all try=1 conf=reply late=0, ms=64-148, none missed; a
30-entry list started (n=30) and ran; #HLFI, #HLFF and the end by a
person's command worked. Not yet tried on a fan: a reset during a list
(resumed, why=reset, why=power), try=2, conf=playinfo, a missed change,
why=taken, and every refusal. The rest of this section has passed the
native tests.

A clip list is a row of slots that the fan plays one after another, round
and round, until something ends it. The fan times each change itself, from
the frame count the list gives for each clip, because the MCU prints nothing
when a clip ends (docs/HOW_IT_WORKS.md, section 8). One list at a time.

Start a list:

    #HLFH<EE><SS><FFFF>...
           EE     how early each clip is cut: 00-99 hundredths of a second
           SS     a slot, 00-99, always two digits; slots may repeat
           FFFF   that clip's length in frames (20 a second), four digits,
                  0020-9999
           1 to 30 entries <SS><FFFF>, digits only, nothing between them

    ;w16,#HLFH60030120070400     slot 03 (120 frames), slot 07 (400
                                 frames), slot 03 again, and so on

The command must be the whole line: at most 187 characters (#HLFH, EE and
30 entries), the longest mesh command. An odd digit count, no entry or more
than 30, a frame count under 20 (the MCU never lists such clips,
docs/HOW_IT_WORKS.md section 4), any other character, a space or trailing
text make it an unknown line. From the mesh the fan drops it without a
trace: no reply, nothing on its console, a list playing goes on, and the
sender does not become the RTERM target. Typed on the console as
`hl #HLFH...`, it prints `#HL:ERROR badcmd (<line>)`. Trailing spaces, CR
and LF are stripped first, as from every line.
Through a WCB the serial line is `;w16,` plus the command, up to 192
characters; a WCB in the owner's droid passed a 30-entry line, 192
characters, to the fan.

The list id is the CRC-32 (zlib's crc32) of the text after #HLFH as
received, written as 8 lowercase hex digits; every [list] line carries it.
In Python: `format(zlib.crc32(line[5:].encode()) & 0xFFFFFFFF, "08x")`. The
example above has id 23e8f781.

What the fan does with a start:

1. The same id as the list playing: nothing changes, and the sender gets
   [list] already. The same id as a list still waiting or starting: nothing
   changes, and the sender gets [list] waiting.
2. Another id: a list running ends (why=#HLFH, to its own starter). The
   node that sent the new #HLFH is the list's starter: every [list] line of
   the list goes to it, whoever sends the fan commands later.
3. The MCU is not READY (just powered up, or NOMCU): the starter gets
   [list] waiting at once, and the list starts if the fan is READY within
   10 s; if not, [list] refused why=nomcu.
4. A #HLFY, #HLFE or #HLFJ test is running, the fan is in maintenance, or
   its command queue is full: [list] refused why=busy.
5. The names: one card listing (`s`, read as #HLFT reads it), and for each
   distinct slot the first clip whose name starts with SS- or SS_ (exactly
   two digits), the rule #HLFT uses. If a slot is still missing, one more
   listing, read until the MCU has been quiet for 1 s. A slot missing from
   both is skipped: its entries are dropped, and started names it in skip=.
   The names are kept whole in a pool of 512 bytes (each name takes its
   length plus one). No answer to the first listing: refused why=timeout;
   names over 512 bytes: refused why=names; no slot found: refused
   why=noslot. After any refused, the fan plays on as it was.
6. [list] started, then entry 1's change at once, then `i` (loop one),
   once per start, after entry 1's change has settled. Positions count from
   1 over the entries kept.

Each change: the fan sends `t <name>` (no card listing: it kept the name)
and waits up to 250 ms, then 30 ms more, for the MCU's "play file" reply.
With no reply, and no byte from the MCU since the send, it sends the same
`t` once more and waits up to 250 ms (try=2); an MCU that is sending
something else gets no second `t`. Still no reply: the MCU settles, then
the fan reads PlayInfo once. If it names the entry's clip, the change
happened (conf=playinfo). Anything else, or no answer, and the change is
missed: the clip before keeps looping in loop one, the starter gets [list]
missed, and the next entry follows 1 s later. Three misses in a row end the
list (why=failed). A missed entry is tried again on the next lap. The clip
or missed line goes out as soon as the change is decided, before the MCU's
settle that ends every change: with a reply, when it comes; without one,
about 3.9 s after the first `t` at most (the sum of its wait budgets,
3.83 s: 280 ms, the second `t`'s 250 ms, a settle of up to 3 s and a
PlayInfo read of up to 300 ms; plus small overruns), however long the MCU
talks after that. The settle that ends the change, up to 3 s, can make the
next change late instead (late=).

Timing: entry k+1's `t` goes play_ms(k) after the first `t` of entry k's
confirmed change.

    play_ms = max(0, FFFF x 50 - EE x 10) ms

With EE 60, the change after a 120-frame clip goes 5.4 s after that clip's
first `t`. A change that is already due when the fan is free goes at once.
After the last entry the list goes on with the first, one lap more (laps
count from 1 and stop at 65535). Between changes, the fan's other work with
the MCU (the heartbeat, its PlayInfo and settings reads, a raw query) starts
only when it will be over before the next change is due
(docs/HOW_IT_WORKS.md, section 8).

Stop the list:

    #HLFF   the list ends (why=#HLFF); nothing goes to the MCU, so the clip
            playing keeps looping in loop one. No list: nothing happens

Ask what the list is doing:

    #HLFI   one [list] line back to the node that asked (not the starter),
            from the fan's own state, with no MCU traffic:
            playing id=<id> pos=<p>/<n> lap=<l> slot=<SS> next=<ms> e=<EE> slots=<SS...>
                    a list plays (one of its clips has been confirmed)
            starting id=<id>
                    a list waits for the MCU, reads the card, or waits for
                    its first confirmed clip
            none id=<id|-> last=<reason|->
                    no list: the last start the fan took since its last
                    boot, and how it ended (last=refused: it was refused);
                    id=- last=- when there was none

The [list] lines are RTERM lines, like #HLFX's replies: a WCB prints them
on its USB as `[TERM:16][list] ...`. Each line is one RTERM frame. A list's
own lines (started, refused, clip, missed, ended, resumed) go to its
starter; the fan prints each of them once on its console (UART0) and sends
it up to 3 times while the send fails. Up to 4 of them wait while the fan
is off the mesh (after a reset, until the mesh is up); a fifth drops the
oldest. The answers to a command (#HLFI's answer to the node that asked;
waiting and already to the node that sent the #HLFH) are sent once, as the
command arrives, and are not printed on the console; a command typed on
the console with hl gets its answer printed there instead. A line can be
lost, so ask #HLFI when one is missing. The keys always come in this
order, with one space between fields, and no line is longer than 160
characters (the longest, playing with 30 slots, has 138).

    [list] started id=<id> n=<n> e=<EE> skip=<SS...|->
    [list] waiting id=<id>
    [list] already id=<id> pos=<p>/<n> lap=<l>
    [list] refused id=<id> why=<busy|nomcu|timeout|names|noslot>
    [list] clip id=<id> pos=<p>/<n> lap=<l> slot=<SS> try=<1|2> conf=<reply|playinfo> ms=<ms> late=<ms>
    [list] missed id=<id> pos=<p>/<n> lap=<l> slot=<SS> ms=<ms> late=<ms>
    [list] ended id=<id> why=<reason> pos=<p>/<n> lap=<l>[ mcu=<same|new|->]
    [list] resumed id=<id> pos=<p>/<n> lap=<l> slot=<SS> next=<ms>

    started  the names are read; sent before entry 1's change
    waiting  the start waits for the MCU (up to 10 s), or a repeat of a
             start that is still waiting or starting
    already  a repeat of the list playing; nothing changed
    refused  the list did not start; the fan plays on as before
    clip     entry p now plays
    missed   entry p's change was not seen; the clip before keeps looping
             and the next entry is due 1 s later
    ended    the list ended; the fan changes no more clips for it
    resumed  after an ESP reset the fan picked the list up again

    id       the list id (above)
    n        the entries kept after the names were read (1-30)
    e        the start's EE
    skip     the slots with no clip on the card, each once, in list order;
             - when none
    pos      <p>/<n>: the entry playing, counted over the kept entries.
             In ended, 0/<n> lap=0 means none had played (n is then the
             start's number of entries)
    lap      1 to 65535 (it stays at 65535)
    slot     the entry's slot
    try      1: the reply came within 280 ms of the first t; 2: a second t
             went out (the reply may be for either)
    conf     reply (the MCU's "play file") or playinfo (PlayInfo named the
             clip)
    ms       from the last t sent to its reply, or to PlayInfo's answer;
             at most 9999
    late     how long after its due time the first t went (0 for entry 1
             of a start); at most 9999
    next     ms until the next change is due (0: due now, or being sent)
    slots    every kept entry's slot, in order
    why      why the list ended (below)
    mcu      after why=power only (section "Reset and power-on" below)

For each list: waiting lines, then refused or started, then the clip and
missed lines in position order, then at most one ended. resumed comes only
after an ESP reset, before any further clip or missed line.

Typed on a WCB, then what the WCB prints (the format; the numbers are made
up):

    ;w16,#HLFH60030120070400
    [TERM:16][list] started id=23e8f781 n=2 e=60 skip=-
    [TERM:16][list] clip id=23e8f781 pos=1/2 lap=1 slot=03 try=1 conf=reply ms=171 late=0
    [TERM:16][list] clip id=23e8f781 pos=2/2 lap=1 slot=07 try=1 conf=reply ms=166 late=2
    [TERM:16][list] clip id=23e8f781 pos=1/2 lap=2 slot=03 try=1 conf=reply ms=169 late=1
    ;w16,#HLFF
    [TERM:16][list] ended id=23e8f781 why=#HLFF pos=1/2 lap=2

End reasons, why= in ended and last= in none:

    #HLFT #HLFG #HLFN #HLFR #HLFP #HLFLA #HLFLO #HLFW0 #HLFW1 #HLFB #HLFV
    #HLFM #HLFU #HLFA #HLFK #HLFO #HLFC #HLFY #HLFE #HLFJ
                 that command ended it (each action has its own token)
    #HLFX        a raw #HLFX line, or a console mcu line, that may change
                 something
    #HLFF        the stop command
    #HLFH        another list replaced it
    upload       a clip lease: an upload, delete or format
    maintenance  the fan left the mesh for maintenance
    taken        the MCU showed another clip, not playing, or loop all,
                 behind the fan's back (below)
    nomcu        the fan went NOMCU
    failed       three changes missed in a row
    reset        an ESP reset the list could not resume from
    power        a power-on found the list in RAM (below)
    refused      in none's last= only: the last start was refused

taken: two PlayInfo readings in a row, each at least 1 s after a change,
name a clip other than the entry's (by its full name) or say it is not
playing; or the first such reading (a doubt) is not cleared by one more
read before the next change; or a settings read finds loop all. No list
`t` goes out while a doubt is open, so the list never plays over what may
be a person's choice.

The fan's power going off (the HoloLifter's relay: STOP, a lowering) ends
a list with no line: both chips lose power.

What ends a list: any fan command but a read ends the list the moment it
arrives, before the command runs. The fan cannot tell a person from the
controller that started the list. No list `t` ever follows a command that
ended the list, even one that arrives during a change.

    COMMAND                                     THE LIST
    ------------------------------------------  -------------------------------
    any #HLF action: #HLFT #HLFG #HLFN #HLFR    ends (why=<the command>), then
    #HLFP #HLFLA #HLFLO #HLFW0 #HLFW1 #HLFB     the command runs
    #HLFV #HLFM #HLFU #HLFA #HLFK #HLFO #HLFC
    #HLFY #HLFE #HLFJ
    #HLFX<line> that may change something       ends (why=#HLFX), then the
    (anything but get_setting, get_playinfo,    line goes to the MCU
    s and md5), and the console's mcu <line>
    the same
    #HLFF                                       ends (why=#HLFF); nothing else
    #HLFH with another id                       ends (why=#HLFH); the new list
                                                starts
    #HLFH with the same id                      goes on (already or waiting)
    leaving the mesh for maintenance (#HLZX,    ends (why=maintenance) as the
    the console's mesh maint, three power       fan leaves the mesh; the ended
    cycles)                                     line goes out first. A held or
                                                refused #HLZX leaves it running
    a clip lease (upload, delete, format)       ends (why=upload)
    #HLFS #HLFD #HLFQ #HLFI; #HLZ lines other   goes on; no MCU work
    than #HLZX; #HLF1 and #HLF0 (ignored, as
    before)
    #HLFX get_setting, get_playinfo, s or md5   goes on; the read waits until
    (or the console's mcu with one of them)     it fits before the next change

Reset and power-on: the list (its entries, names, the entry playing and
the lap) is kept in RAM that survives an ESP reset, but not a power-up.

    after an ESP reset         the fan waits for the MCU (up to 10 s) and
    (not a power-on)           reads PlayInfo. If the MCU is in loop one
                               and plays the current entry's clip or the
                               next one's: [list] resumed ... next=<ms>,
                               the next change timed from PlayInfo's
                               progress (a clip may end up to about 1 s
                               early). Anything else: [list] ended ...
                               why=reset
    after a power-on with      the fan never resumes. It reads the MCU,
    the list still in RAM      then sends [list] ended ... why=power ...
    (an ESP-only power-on      mcu=same: the MCU is in loop one and plays
    reset, or a very short     the list's current or next clip (only the
    cut)                       ESP restarted); mcu=new: anything else;
                               mcu=-: the MCU did not answer

These lines go to the list's starter once the mesh is up. A command that
ends the list first wins. The fan never starts a list by itself.

## Node commands: #HLZ (both nodes)

    #HLZP<0|1>      query replies off / on (broadcast; default on)    saved, live
    #HLZI<1-19>     node id                                           saved, after reboot
    #HLZN<alias>    alias / WDP name: 1-24 of A-Z a-z 0-9 _ . -,
                    not starting with a digit                          saved, after reboot
    #HLZKS<p>=name  Wi-Fi profile p (1 = home, 2 = DroidNet) SSID       saved
    #HLZKP<p>=pass  profile p passphrase (empty = open network)         saved
    #HLZKS<p><hex>  the same SSID, in hex                               saved
    #HLZKP<p><hex>  the same passphrase, in hex (empty = open network)  saved
    #HLZX<p>        enter maintenance mode on profile p (see docs/MAINTENANCE_API.md)
                    HoloFan 0.9.21 only (on a fan in 0.9.22: the hold, its
                    first line, the join at 20 s and the 120 s return; the
                    repeat after each command and the 10 min return
                    untried): in the fan's first 20 s after a boot it is
                    held, and the fan says "[maint] starting up: joining
                    profile <p> in <s> s", again after every command until
                    the hold ends at 20 s. A session a WCB's #HLZX started
                    goes back to the mesh by itself when nobody uses it:
                    "[maint] returning to mesh (no client came within
                    120 s)" or "... (no request for 10 min)"
                    (docs/MAINTENANCE_API.md)
    #HLZQ           query (reply):
                    #HL:NODE id=.. name=.. reply=on|off ch=.. q=.. v2=<0|1> up=<0|1>
                             rx=.. rej=.. crc=.. dup=.. rt=.. gu=..
                    (rx frames accepted, rej gate rejects, crc checksum
                     failures, dup duplicates dropped, rt retries, gu sends
                     given up)

Plain text (HoloLifter 1.0.1, HoloFan 0.9.14) is the rest of the line after
'=', case and spaces kept: #HLZKS1=My Home. It cannot carry a '^' (a WCB
splits lines there) or a trailing space (trimmed from every line); send
those in hex: SSID "My Home" is 4D7920486F6D65, so #HLZKS14D7920486F6D65.
Spaces passing through a WCB untouched is untested.

Security: WCB meshes are unencrypted, so these can be sniffed by anyone in
radio range. The mesh password, MAC octets, channel and peer floor can only be
changed over USB (HoloLifter) or the fan's UART header, so a mesh command can
never cut a node off the mesh.

## Fan console (UART0, 115200 baud)

The fan's console is on its programming header (README.md, "Connecting the
fan"): holes 3 and 4 at 115200 baud. `help` prints:

    HoloFan <version> console (UART0 115200):
      hl <#HL...>                  run a mesh command locally (e.g. hl #HLFS)
      mesh                         show mesh config and counters
      mesh pw <pw> | oct <hh> <hh> | ch <1-11> | q <0-20> | crc on|off
      mesh id <1-19> | name <alias> | reply on|off
      mesh ssid <1|2> <name> | pass <1|2> [pass] | clear <1|2> | off | restart
      mesh maint <1|2>             maintenance mode (Wi-Fi + HTTP OTA) on profile 1|2
      radio                        ESP-NOW receive diagnostics
      mcu <cmd> [args]             send one line to the LED/SD MCU, print its raw reply (never v)

The `mesh ...` settings are the same as on the HoloLifter's USB console; the
mesh password, MAC octets, channel and peer floor can only be set here, never
over the mesh.

HoloFan 0.9.22 (not yet tried on a fan): an `mcu` line that may change
something (anything but get_setting, get_playinfo, s and md5) ends a clip
list (why=#HLFX), as the same line through #HLFX does. A list started with
`hl #HLFH...` prints its [list] lines on the console.

Bench and diagnostics only: #HLFY, #HLFE, #HLFJ and #HLFK. They exist to
measure the fan.

## Design rationale

Why #HL: no overlap with the ~316 commands of the droid ecosystem (MarcDuino,
WCB, JawaLite, FlthyHPs, HCR Vocalizer, motor controllers). Prefixes deliberately avoided: @ (MarcDuino),
? (WCB config), ; (WCB routing), <> (Vocalizer), DT and S (FlthyHPs), #LE
(JawaLite), and bare single letters.
