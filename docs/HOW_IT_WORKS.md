# How the HoloFan works

What this firmware knows about the fan, for anyone who wants to change it or
port it. Everything here was observed on one Pixel Arc Atom PRO (vendor model
F-S12, stock firmware 1.1.0) unless it says "untested". It describes the
fan's wiring and protocols only; it is not a description of the stock
firmware's code.

## 1. Two chips

The fan's controller board (silkscreen F_S12+_V1.1) sits at the tail of the
spinning rotor arm. It carries two processors that share one supply:

- An Espressif ESP8684, which is an ESP32-C2 (revision v1.2): single-core
  RISC-V, Wi-Fi 4 and Bluetooth LE, 40 MHz crystal, 2 MB flash in the
  package. It does the radio and the control. This firmware replaces its
  software.
- A second chip marked F460JEUA, by its marking an HDSC HC32F460 (Arm
  Cortex-M4). It drives the LEDs, reads the clips from the microSD card
  (slot TF1) and plays their audio. This document calls it "the MCU". Its
  firmware is not touched.

The board also has a buck regulator (XL1509), a PCB antenna and a row of five
unlabelled holes, the programming header. The fan is powered through its
USB-C socket; the speaker is in the stationary body.

![The controller board: ESP8684, crystal and the five-hole header](images/header-and-esp8684.jpg)

![The board in place at the tail of the rotor arm](images/rotor-tail.jpg)

## 2. The programming header

Five holes in a row. Hole 1 is at the pin-1 bracket, a short white bar
printed across that end of the row, nearer the antenna wire (ANT1); hole
5 is next to the board's angled corner:

    hole 1  GND
    hole 2  GPIO9   strap: held to GND (through about 330 ohm) at power-up
                    = ROM download mode
    hole 3  fan RX  (U0RXD)  <- adapter TX
    hole 4  fan TX  (U0TXD)  -> adapter RX
    hole 5  3V3     feeds the board's logic and the LEDs

![The five holes, numbered](images/header-holes-numbered.jpg)

There is no EN (reset) pin: a reset means removing and reapplying 3.3 V. The
other boot strap, GPIO8, is not on the header; holding GPIO9 low alone was
enough for download mode on our fan. The ROM prints its boot log on this UART at
115200 baud. Powered from the header, the LEDs light up (their inrush can
make a weak 3.3 V source dip for seconds); the rotor motor does not run.

The eFuses of our fan: no flash encryption, no secure boot, download mode
enabled. That is what makes it possible to read the stock firmware back and
to flash this one. A fan with any of these locked cannot take this firmware
(fanflash.py check refuses it).

## 3. The UART link to the MCU

UART1 at 230400 baud, 8N1: ESP TX on GPIO4, RX on GPIO5 (pull-up), set up
exactly as the stock firmware does. Other lines the ESP drives or reads:

    GPIO3   output, idle high, a ~20 ms low pulse every 2.5 s (heartbeat)
    GPIO10  output, idle high (manual chip select for the SPI upload)
    GPIO18  input with pull-up (the MCU's upload handshake, section 4)

Commands are text lines, `<cmd>[ <arg>...]\n`; the MCU answers with raw text.
A blank line or two (`\n\n`) wakes its parser. The commands this firmware
uses:

    get_setting     -> "setting <ble> <loop> <brightness> <volume> <angle> <model>"
                       e.g. "setting on all 2 3 164 F-S12"
    get_playinfo    -> PlayInfo "<name>" <state> <progress> <total>
    s               list the clips, one name per line
    t <name>        play that clip
    g / h           play / pause
    f / e           next / previous clip
    m <1-3>         volume (there is no 0)
    k <1-3>         brightness
    i / j           loop one / loop all
    c / d           Bluetooth on / off
    a / b           panel switcher on / off
    o <v>           angle
    u <name>        delete a clip
    w <name> <size> create a clip for an upload (answers CT, or CF)
    v               FORMAT THE SD CARD

`v` erases every clip. The firmware sends it only for the maintenance API's
explicit format request (POST /api/card/format?confirm=FORMAT-SD-CARD); it
is refused over the mesh and on the console.

Timing matters. The MCU drops or misreads a line that arrives while it is
still busy with the previous one (a get_setting sent 4 ms after a volume
change once ran as "previous clip"). The firmware therefore waits until the
MCU has been quiet for 300 ms (at most 3 s) after every action, which is why
the mesh commands are queued and paced. Since 0.9.19 it also waits (at most
3 s more) after a clip listing that filled its buffer or was still being
printed at the timeout, and before it deletes the partial file of a failed
upload (host-tested; not yet tried on a fan). Since 0.9.27 the mesh side
buffers no listing: #HLFG, #HLFT and the catalog refresh (#HLFD's n=, the
boot line's clip count, idx=) read it in 128-byte pieces as it arrives and
keep only counts (the clip count, a clip's place) and #HLFD's one line, so
they have no cap on the number of clips. Their limit is time: they see the
names the MCU prints within about 4.5 s of an "s", about 100 KB at the
link's 230400 baud (how fast the MCU lists a large card is not measured).
The catalog refresh still waits that 1 s of quiet after a listing over 1 KB,
and #HLFT / #HLFG wait for it before they read the listing a second time.
A read ends at a quiet window (350 ms, the second read's 1 s), and a pause
inside the listing (even inside a line) would end it early: the rest of
that listing then comes first in the next read, which counts places from a
clip further down. So a place (#HLFG's nth, idx=, the refresh's count)
counts only from a read that begins at the card's first clip: one that
starts after the MCU has answered get_playinfo or get_setting with nothing
from it since (not the get_playinfo #HLFG and #HLFT ask, below; the bytes
the read's own drain drops before its "s" count too; the answer is taken
to mean that it has printed what came before: the MCU answering a line
only then is untried), or whose first clip name is the one such a read
began with. After a first read that started so and ended at a line end
before any clip, the second read counts if the wait before it read no clip
name and ended at a line end, and its own drain dropped nothing; a clip
name that wait read is the card's first, and the second read counts only
if it begins with it.
#HLFG reads again when the first read does not count, and gives badindex
rather than another clip when neither does; #HLFT plays the clip it found
with idx=0 (at once when its first read found it on a whole line); the
refresh keeps the count and line it had (err=timeout, idx=0); #HLFC and the
refresh at the end of an upload ask get_playinfo first, twice if the first
gets no answer. #HLFG and #HLFT right after another listing read of the
fan's, with no answer between, ask get_playinfo first too, so an MCU that
answers costs them no wait; only without an answer do they wait for 1 s of
quiet, and no "s" goes to an MCU still printing after 3 s (nor does the
refresh's wait after a listing over 1 KB count that listing as done when it
ran to 3 s). That answer lifts only the wait: their read still counts only
if its first clip name is the card's first clip as known, so an MCU that
answers during a pause in its listing and prints the rest after it gets the
clip asked for (after a second read) or badindex from #HLFG, never another
clip; with none known (after a clip lease whose refresh got no answer, or a
READY read that held no whole clip name) #HLFG gives badindex until a read
after the PlayInfo poll starts clean. Counting stops where a read's first
clip name comes again: that is the next listing (a card's clip names are
unique). (0.9.27: host-tested; not yet tried on a fan; whether the MCU ever
pauses inside its listing is untried.)
Maintenance mode still reads the listing into 4 KB: GET /api/clips,
DELETE's lookup and the uploads' exists check see about 100 names
(docs/MAINTENANCE_API.md), and the console's raw "mcu s" (and #HLFX s)
shows its first 1 KB. (0.9.27: host-tested; not yet tried on a fan.)

At every power-up the MCU starts at volume 3, Bluetooth on, loop all, and a
clip upload resets it to the same state; after an upload the firmware puts
back the volume, loop mode and brightness it had, and switches Bluetooth to
the saved choice. Since 0.9.24 the firmware sets volume 1 as soon as the MCU
answers (host-tested; not yet tried on a fan); until then, for the first
moments after power-up, the MCU plays at 3. Since 0.9.26 it then sets loop
one, so a clip played by number repeats until another is played, however the
fan was powered; #HLFLA asks for loop all until the next power-up.

A busy MCU can answer `s` with nothing, or only with the late `mculog:` line of
the command before it. On 0.9.24 that left the fan with an empty clip list at
one of three power-ups, right after it set the volume. Since 0.9.25 the fan
asks again, up to three reads in all, when a listing brings no clip name or
no answer: at every connect and for `#HLFT<NN>`; since 0.9.27 for `#HLFG<n>`
too. Since 0.9.27 a read again waits for the quiet first, as the listing check
above does; at a connect, a read that ended inside a line (a pause in the
first clip's line), or one that did not begin clean, is not read again. A
silent MCU can then hold a connect or `#HLFC` for up to about 13 s and
`#HLFT` / `#HLFG` for up to about 5.5 s before err=timeout (worked out from
the waits, not measured). (Host-tested; not yet tried on a fan.)

Since 0.9.29 `#HLFT<NN>` plays without reading the card first. Every whole
listing read (at connect, `#HLFC`, the return to the mesh after an upload)
keeps the card's names by slot, and `#HLFT` plays the kept name straight
away; on the droid each read before a play cost about 0.6 s. A clip lease
that changed the card drops the kept names, so the plays after it read the
card as before until the next whole read. A slot the kept names lack is
looked for on the card as before. A `t` now goes on as soon as the MCU says
`mculog:play file.` (as a clip list's does), so that line reaches the WCB as
the clip starts instead of after a 300 ms settle.

## 4. Clip upload over SPI

SPI2 in mode 0 at 40 MHz: MOSI GPIO7, MISO GPIO2, SCLK GPIO6, hardware chip
select on GPIO0 plus the manual one on GPIO10. An upload is:

1. `w <name> <size>` on the UART; the MCU answers `CT` (created) or `CF`.
2. The clip goes out in 1440-byte SPI frames, in windows of 20 frames
   (28,800 bytes). After each window the MCU holds GPIO18 low while it
   stores the window; the ESP counts the low samples, and never lets more
   than one extra window be outstanding (the same handshake the stock
   firmware uses).
3. The last window is padded with zeros to the full 28,800 bytes. The MCU
   ends with `RT` (received) or `RF` (failed). The firmware waits 10 s for
   it; 0.9.19 also looks for it in what the MCU printed right after the
   last frame, where earlier versions could miss it (host-tested; not yet
   tried on a fan).

The MCU aborts a transfer when data stops for roughly 2.6 to 5 s. Wi-Fi from
inside a droid can stall for longer, so the firmware never streams straight
from the network: it stages the clip in the spare OTA partition (up to
855,360 bytes, 594 frames, ahead of the MCU; computed from the ring's size)
and paces the SPI side from there
(docs/MAINTENANCE_API.md, "Resumable upload").

Clip names are `NN-<name>.bin` (NN = a slot number, 0-99, for #HLFT). Clips
shorter than about one second (20 frames) are written but never listed by
the MCU, and cannot then be deleted except by formatting the card: make test
clips at least 30 frames long.

## 5. Clip format (F-S12)

    file    812-byte constant header (starts EE 37; no geometry or length
            in it), then frames, then zeros up to a multiple of 28,800 bytes
    frame   video, then 1,600 bytes of audio
    video   520 lines x 6 bit-planes x 24 bytes = 74,880 bytes
            (64 LEDs x 3 colours = 192 bits = 24 bytes per plane)
    plane   leading zero pad bits (none at 64 LEDs), then for each LED, rim
            first, its blue, green and red bit, most significant bit first;
            plane 0 holds the most significant brightness bit
    audio   unsigned 8-bit mono, 32,000 Hz, 0x80 = silence; 20 frames/s
    total   76,480 bytes per frame

Line 0 points to 3 o'clock and the lines run counter-clockwise (tested with
a spokes clip). The header is the same for every model and is published by
github.com/zackmcmurrin-dev/holo-fan-linux (protocol/ee37-header.bin).

Other models use other geometries, and a clip made for one plays as
shapeless snow on another (tested: an 85x400x6 clip on our 64x520x6 fan):

    Atom PRO   F-S12    64 x 520 x 6    tested
    Atom PRO+  F-S12+   85 x 400 x 6    untested on its own fan
    Atom SE             48 x 300 x 5    untested

tools/holofan_clip/clipgen.py makes clips for any geometry.

![Four steady rings from a native 64x520x6 clip](images/rings-64x520x6.jpg)

![The rotor's LED strip](images/rotor-led-strip.jpg)

## 6. Flash layout and rollback

The first wired flash (firmware/holofan/fanflash.py first) replaces the
stock bootloader and partition table with ESP-IDF's rollback bootloader and
this table:

    nvs       0x009000  0x006000   kept exactly where the stock firmware had it
    ota_0     0x010000  0x0F0000
    ota_1     0x100000  0x0F0000
    otadata   0x1F0000  0x002000

The flasher never erases the flash. Its backup only reads; its first flash
and its app-only recovery flash never erase or write NVS. Its restore writes
the chip's own 2 MB backup back, and with it the NVS contents that backup
holds. NVS holds the chip's RF calibration and the stock firmware's own
data, which the stock firmware needs again if you ever restore it. This firmware keeps its settings in its
own namespace, "hlmesh", and does not let the Wi-Fi driver store anything in
NVS. One thing outside "hlmesh" can still change: ESP-IDF's radio library
keeps its calibration under "phy" and rewrites that entry when what is
stored is missing or fails its check (read in ESP-IDF's phy_init.c; whether
it happens on this fan has not been checked). The wired backup holds the
original, and restore_stock.sh puts it back.

After the first flash every update is an OTA in maintenance mode. A new
image boots in the bootloader's pending-verify state and keeps itself only
if it reaches the mesh within 30 s; otherwise the bootloader goes back to the
previous image on its own (tested up to 0.9.18, where a started radio
counted as reaching the mesh). Since 0.9.19 the image must receive a frame
from another node of the mesh; that rule is not yet tried on a fan.

## 7. Transmit power

The ESP's radio shares the fan's supply with the audio. The firmware
transmits on the mesh at 8 dBm by default: on our fan, 20 dBm bursts at
volume 3 caused brownout resets of the ESP, and at 8 dBm normal clips played
clean. `#HLFO<dd>` changes it (02-20 dBm, saved). Maintenance mode (Wi-Fi)
always transmits at 20 dBm, so the fan plays at volume 1 while in maintenance
and restores the volume afterwards.

The audio alone also loads that supply, and the picture skips while sound
plays. Measured 2026-12-14 on our fan (0.9.22, raised in the dome, a 3.9 s clip
with the holoprojector hum, `#HLFE3730`), the share of 1 ms samples under
each level:

    volume   under 3.10 V   under 2.92 V   under 2.51 V
    3        32-33 %        8-9 %          0.15 %
    2        8 %            0.7 %          0.02 %
    1        4 %            0.2 %          0.04 %

The owner saw the skipping at 3 and found it better at 1. So since 0.9.24 the
fan starts at volume 1 and warns when a command sets 2 or 3. docs/TODO.md
has what is left to find out.

The supply dips for as long as a transmission lasts, so since 0.9.17 the fan
sends its mesh frames at 11 Mbps (a WCB sends at ESP-IDF's default, 1 Mbps):
a 250-byte frame is on air for about 0.4 ms where it was about 2.4 ms. Bench
2026-11-13, fan in the dome at volume 3, `#HLFJ` at 8 dBm, 20 bursts per
level: at 1 Mbps every burst took the supply under 3.10 V and up to 20 of 20
under 2.92 V; at 11 Mbps none went under 3.10 V. Query replies heard at a
WCB: 15 and 16 of 20 at 1 Mbps, 20, 19 and 20 of 20 at 11 Mbps. Both WCBs of
the test droid heard the fan at 11 Mbps; other distances are untested. At
20 dBm some bursts still dip (14 of 20 under 3.10 V, 2 of 20 under 2.76 V),
so the 8 dBm default stays.

Since 0.9.21 the fan starts no maintenance join in its first 20 s after a
boot; a request that comes earlier waits, and the fan says so
(docs/MAINTENANCE_API.md). On 2026-12-12 (fan 0.9.20, in a droid) a join
sent a few seconds after the fan was powered up was followed by an ESP
restart, and the fan came back on the mesh without saying so. The same day
it also restarted once on the mesh with no join, within about 12 s of a
power-up. The cause is not proven. The likely one is the supply: the first
seconds after power-up are already its busiest (the MCU starting up, the
start-up clip at the power-up volume, the power-cycle count written to flash
at 10 s), and a join adds Wi-Fi at 20 dBm on top. The 20 s hold keeps the
join clear of all of that. 0.9.21 also reports any restart by itself
("[fan] restarted (rst=N)"). On 2026-12-14 (fan 0.9.22, in the owner's
droid) five Syncs asked for 5 s after power-up were each held and finished
on the first try. In the same session the fan's ESP restarted twice on a
brownout, 26 s and 56 s after power-up, before the Sync that check started
60 s after power-up, and reported each (rst=9); the MCU kept playing. So
restarts come without a join too, and the cause is still not proven. Not
seen again that day: every later boot was a power-up (rst=1).

`#HLFQ` reports the last reset reason (rst=9 is a brownout);
docs/SERIAL_COMMANDS.md has the bench instruments.

Since 0.9.30 the fan rides out a short brownout instead of restarting (built
and host-tested; not yet tried on a fan). Up to 0.9.29 ESP-IDF's brownout
handler restarted the ESP at every dip under the detector's level (level 7,
about 2.51 V, the most lenient there is), often in the middle of an upload.
During `#HLFE` runs, which turn that restart off, the ESP went under 2.51 V
and kept running and reporting. 2.51 V is below the ESP8684's rated minimum
supply (3.0 V, its datasheet), so what the fan rides through is a brief dip outside the
chip's specification; the limits below keep it brief.

The detector stays at level 7 and still raises an interrupt; 0.9.30 puts its
own handler in ESP-IDF's place (firmware/holofan/components/bod_guard; the
rules are lib/FanLogic/BrownoutRide.h). At a dip:

    a flash write or erase    restart at once, as ESP-IDF did (rst=9), with
    under way                 the detector's flash close on during the write.
                              A page program or an erase at that voltage may
                              leave bad bits nothing checks. An OTA cut short
                              leaves the old image running (the new one is
                              only chosen at the end, after its check); NVS
                              is built to survive a cut write
    anything else             a guard task looks every 1 ms whether the
                              detector tripped again. The first look with no
                              new trip ends the dip: it is counted and the
                              fan goes on
    still low after 50 ms     restart (esp_restart, reported rst=9). Sound
                              follows the wave (a 20 Hz bass note dips for at
                              most 25 ms) and a mesh frame is on air for
                              0.4 ms, so 50 ms under 2.51 V is a supply that
                              has dropped, not a dip
    20 dips, or 200 ms under  restart the same way (a "storm"). At volume 3
    the level, within 1 s     the measured share under 2.51 V is 0.15 %,
                              1.5 ms a second

After each dip, for 250 ms (the hold), flash writes wait (at most 300 ms
each: the mesh task saves too and must keep answering within the mesh's
500 ms retry window), each new SPI upload window waits, and the radio
transmits at 2 dBm, then goes back to its power. The detector no longer
powers the radio down or closes the flash at a dip (it did both under
ESP-IDF's handler, which then restarted). The task watchdog and the
interrupt watchdog are untouched, so a hang still restarts the ESP. While
`#HLFE` or `#HLFJ` runs, the instrument has the detector and nothing is
ridden or restarted (as before).

What the fan says: "[fan] brownout ridden (n=<dips>, ms=<longest>,
total=<since boot>)" at most every 10 s, and a restart it chose says why at
the next boot ("[fan] restarted (rst=9), brownout too long" or "...,
brownout storm"); `#HLFQ` has bod=<ridden>/<longest ms>
(docs/SERIAL_COMMANDS.md). This does nothing for the picture skipping or
the red tint while sound plays: the MCU and the LEDs see the same dips.

## 8. Clip lists (HoloFan 0.9.22)

HoloFan 0.9.22 plays a clip list by itself: one line, `#HLFH...`, gives
each clip's slot and length in frames, and the fan changes clips on its own
(docs/SERIAL_COMMANDS.md, "Clip lists"). It ran on a fan in the owner's
droid on 2026-12-14: lists of 2, 8 and 9 clips made 72 changes, each
confirmed by the MCU's reply to the first `t` (64-148 ms after it), none
late and none missed (firmware/holofan/README.md, "0.9.22 on a fan"). Not
yet tried on a fan: a second `t`, a change confirmed by PlayInfo, a doubt,
and a reset during a list. The measurements quoted below were made on our
fan in a droid on 2026-12-12, before 0.9.22, with the `t` lines sent from
outside the fan.

Why the fan times the clips. The MCU prints nothing when a clip ends: in
43 restarts and moves between files, in loop one and in loop all, it
printed no line at all, and PlayInfo shows a change only when asked. What
can be known is a clip's length: f frames at 20 a second (section 5); in
loop one each play measured 0.2-0.27 s shorter than f / 20 s, close to
(f - 4) / 20 s. The card listing holds names only, so the fan cannot work
the lengths out; the controller that loaded the clips knows them and sends
them in the start line.

Timing. For entry k with f frames and the line's early value EE:

    play_ms(k) = max(0, f x 50 - EE x 10)
    due(k+1)   = sent(k) + play_ms(k)

sent(k) is when the fan sent the `t` that the MCU confirmed for entry k (the
first send when there were two, or when only PlayInfo saw the change: the
next change then comes up to about 0.28 s early, never late). Each change
is timed from the one before, never from the start, so errors do not add
up. EE cuts each clip short so the next `t` lands before the old clip
restarts. With EE = 60 a `t` should land about 0.4 s before the restart,
and a second `t` (about 0.28 s after the first) still about 0.1 s before
it; that is worked out from the measurements, not yet checked on a fan
(the lists run on it were not filmed, and none needed a second `t`).
The cost is about 0.4 s off the end of each clip.

Confirm, resend, check. A `t` makes the MCU print "mculog:play file.": on
2026-12-12 about 168 ms after the send (95% within 204 ms, with the mesh
hop), and the picture changed with no black frame and no silence. One
`#HLFT` in 20 was lost inside the fan, with no line. So the fan waits up to
250 ms for the reply, then 30 ms more, and sends the same `t` once more only
if the MCU has sent no byte at all since the first: a silent MCU is not busy
talking, and one that is talking may drop a line sent into it (section 3).
The UART is not emptied between the two sends, so a reply that comes late
for the first still counts. With still no reply, the MCU settles and one
PlayInfo read decides: the entry's clip (by its full name) means the change
happened; anything else means it was missed, and the next entry goes 1 s
later. Three misses in a row end the list. The clip or missed line is
queued for the starter once the change is decided, before the settle that
ends the change, so it is at most about 3.9 s behind the first `t` (the sum
of its wait budgets, 3.83 s, plus small overruns: each UART wait can run
about 10 ms over, and the mesh task needs a 5 ms pass to send it). That
closing settle, up to 3 s, can delay the next change instead; late= shows
it.

Loop one is the safety net. When a change is late or lost, loop one makes
the MCU restart the old clip, still lit, with a gap of about 93 ms in the
hum (measured), instead of moving to the next file on the card; in loop all
one such move showed 2.3 s of black. The fan's own idea of the loop mode can
be stale (a remote or Bluetooth can change it unseen until the next settings
read), so the fan sends `i` once per start, right after entry 1's change.
Loop all seen at a later settings read ends the list (why=taken).

The hush. The fan's other work with the MCU can hold the link for 0.1 to
3 s, and the MCU drops a line sent while it is busy. So before each change
an exchange starts only if it will be over before the change is due: now
plus its room no later than the due time. Each exchange is checked as it is
about to start: once a poll's settings read has finished, its PlayInfo
read is checked against the hush again, at that moment's clock. Whatever
does not fit waits until after the change, in its order.

    EXCHANGE                                       ROOM     WHY
    ---------------------------------------------  -------  -----------------------------
    heartbeat (pin samples, GPIO3 pulse)           300 ms   about 100 ms of busy-wait
    an action the fan queued itself (a person's    800 ms   one line and its 300 ms
    action ends the list instead)                           settle
    PlayInfo poll                                  1.5 s    300 ms wait, then 1 s of
                                                            settle when it gets no answer
    settings read (no Bluetooth switch while a     1.6 s    400 ms wait, then 1 s of
    list runs)                                              settle
    raw get_setting or get_playinfo                2.4 s    2 s when the MCU does not
                                                            answer
    raw s or md5; a catalog refresh, slot play     4.5 s    a long reply and up to 3 s
    (#HLFT), index play (#HLFG, 0.9.27) or                  of settle
    Bluetooth switch the fan queued itself;
    the first settings read after a clip lease
    (it also puts the volume, loop mode and
    brightness back)

A heartbeat that waited runs right after the change, so clips shorter than
its room never starve it. The Bluetooth switch that a settings read can
start waits until the list ends. Inside the hush only the change itself
runs, and the one doubt read below.

What a person's command does. Every command reaches the fan through a WCB,
so it cannot tell a person from the controller that started the list. Any
fan command but a read ends the list the moment the mesh task receives it,
before it is queued (the table in docs/SERIAL_COMMANDS.md). The MCU task
checks that the list is still the live one before every list `t`, so a
command that ended the list is never followed by one, even when it arrives
during a change. Changes behind the fan's back (the MCU's own buttons or
remote, Bluetooth) show only in PlayInfo. One reading, at least 1 s after a
change, that names another clip or says not playing is a doubt: the fan
reads again at once if a PlayInfo read fits before the change, or else
once with no settle, up to 0.5 s before it. A second disagreeing answer, or
none, ends the list (why=taken), and no list `t` goes out on an open doubt,
so the list never plays over what may be a person's choice.

The record across a reset. The list's entries, names, entry playing and lap
live in a 624-byte record in RAM that keeps its bytes through an ESP reset
(.noinit; the C2 has no RTC memory). A magic number and a CRC-32 reject what
a power-up leaves there. The record is sealed again after each change, so a
reset in the middle of a change leaves it one entry behind. An ESP reset
does not restart the MCU, which goes on playing, so after a reset that is
not a power-on the fan resumes if the MCU, in loop one, plays the current
entry's clip or the next one's. The ESP's clock has restarted, so the time
already played comes from PlayInfo's progress p, in whole steps that
measured 0.99 a second, and the fan assumes the most: the next change is
due at t_ask + max(0, play_ms - (p + 1) x 1011 ms), t_ask being when the
get_playinfo line went out. A clip may end up to about 1 s early and never
replays its start. A power-on never resumes a list, but it may be the ESP's
alone (a deep supply dip, the relay still on, the MCU still playing), so the
fan tells the starter which it found (why=power, mcu=same or new). The
record sits after the 0.9.20 and 0.9.21 records in RAM, so an OTA from
0.9.21 keeps those where they were (checked in build/holofan.map: their
addresses did not move).

Memory and stacks. The 0.9.22 build has 952 bytes more static RAM than
0.9.21 (the record, the list's mailbox and runner, and a ring of 4 report
lines), none of it on the heap, and its image is 846,176 bytes of the
983,040-byte OTA slot. The list's work with the MCU runs on the MCU task,
whose stack is 4,608 bytes (at most 3.0 KB used on the bench in 0.9.18,
before lists); a change's reads put 1 KB reply buffers on it, as the
PlayInfo poll always has. `#HLFQ` reports both tasks' stack high-water marks
(hwm=): on a fan, 1,736 bytes free on the MCU task and 2,088 on the mesh
task, before the lists of 2026-12-14 and the same after two of them (the
30-entry list and the list with a maintenance session). It was not read in
the boots of the 8- and 9-clip lists, the longest: the fan loses power each
time the lift is lowered, so each list ran in a boot of its own.

The 0.9.23 build (0.9.27 keeps its catalog code; its own sizes are not
measured) has 5,632 bytes less static RAM than 0.9.22 (.bss 41,456
bytes instead of 47,088; the heap grows by as much): the fan no longer keeps
three copies of a 32-name catalog, only the clip count, one clip's name and
place, the card's first clip name (the listing check above), and #HLFD's
188-byte line (kept twice: by the controller and for the mesh task).
.dram0.data, IRAM and the .noinit records did not move. Its image is
848,224 bytes. The catalog refresh no longer puts a 1 KB reply buffer on
the MCU task's stack (its frame is 464 bytes instead of 1,136, by the
compiler's stack-usage report); the PlayInfo read and the settings read,
each with a 1 KB buffer (frames of 1,344 and 1,184 bytes), are still the
largest. #HLFC's get_playinfo, and the one #HLFG and #HLFT ask before a
listing read that follows another, run under the command's frame (352
bytes), about as deep as the PlayInfo read of the restore after a clip
lease. The wait before #HLFT's and #HLFG's second read keeps a clip name
finder on the stack (a frame of 272 bytes instead of 32), and the UART's
read-only wait now hands what it reads on in pieces (its frames together
256 bytes instead of 224). The second read then goes about 1 KB deep from
the command's frame down, the PlayInfo read under the command about 1.8 KB.

## 9. Playback timing (bench, HoloFan 0.9.20)

Measured in one bench session on 2026-12-12, HoloFan 0.9.20 on the ESP,
clips at 20 frames/s. Times come from the fan's replies logged at a WCB and
from a 60 fps phone video; the video times may read 15-35 ms short.

The MCU prints nothing when a clip ends: no line at any of 89 restarts in
loop one or moves to the next clip in loop all. Every line it printed
answered a command. get_playinfo shows the end (progress falls to 0, or
the name changes), and its state stays "playing" in every reply, never
idle.

    total     whole seconds: floor((frames - 5) / 20) for all 13 clips
              seen (4 for a 4.80 s clip)
    progress  steps about once per 1.01 s
    one play  about (frames - 4) / 20 s, 0.2-0.27 s shorter than
              frames / 20
    loop one  each restart leaves a sound gap of about 93 ms (p95 94 ms);
              the picture stays lit
    loop all  plays the clips in name order, which is the order of the
              clip listing (s)

Changing clips, 20 sends of each, median times from the send at the WCB:

    #HLFT<NN>       picture about 0.41 s, sound about 0.75 s, the MCU's
                    reply line about 0.85 s (p95 0.88 s). Seamless: 0 ms
                    of black and 0 ms of silence. 1 in 20 was lost with
                    no reply and no busy answer; the old clip played on
    #HLFXt <name>   picture about 64 ms, sound about 381 ms; also 0 ms of
                    black and 0 ms of silence; 20 of 20 ran

Asking get_playinfo (as #HLFXget_playinfo) while a clip plays is not
free. At 2 Hz the fan gave occasional "[mcu] busy" answers (its raw-line
queue was full; 2-6 in a run of 2 or 3 minutes), and once the sound
dropped out for 13.9 s while the picture stayed lit. At 4 Hz it answered
at about 2.1 Hz and gave "[mcu] busy" to about half the asks (335 of
720). Whether the asks caused the dropout was not settled.
