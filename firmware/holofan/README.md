# HoloFan firmware (ESP32-C2)

Replacement firmware for the ESP32-C2 (ESP8684) in a Pixel Arc Atom PRO
holofan. It joins a WCB ESP-NOW mesh as node 16 "HoloFan" and drives the
fan's LED/SD controller ("the MCU") over UART1. Commands:
docs/SERIAL_COMMANDS.md. How the fan works: docs/HOW_IT_WORKS.md. The
top-level README.md is the place to start; this page is for developers.

The fan runs from ota_0 / ota_1 under ESP-IDF's rollback bootloader. After
the one wired first flash, updates arrive over Wi-Fi in maintenance mode
(`;wHoloFan,#HLZX1` on a WCB, or three power cycles of 2-10 s each), and a
new image must reach the mesh within 30 s or it rolls back by itself (since
0.9.19: receive a frame from another node, so keep a WCB on and in range).
Since 0.9.21 no maintenance join starts in the fan's first 20 s after a boot:
an earlier request is held until then; and a session a WCB's #HLZX started
goes back to the mesh by itself when nobody uses it: no client within
120 s, or no new connection for 10 min (lib/FanLogic/MaintStart.h,
docs/MAINTENANCE_API.md). Neither is tried on a fan yet.

## Layout

    main/                 app_main, mesh task (FanMesh), MCU task (FanMcu),
                          console, sag meter
    components/wcbcore    compiles ../../lib/{WcbCore,NodeConfig,MaintCore,
                          HolofanProtocol,FanLogic,LiftCommands}
    components/wcb_idf    ESP-NOW radio adapter (MeshRadioIdf), NVS settings
                          (ConfigStoreIdf)
    components/mcu_link   UART1 + GPIO link (McuUart) and SPI upload (McuSpi)
    components/maint_idf  maintenance mode: Wi-Fi, mDNS, HTTP API, OTA, uploads
    partitions.csv        nvs, ota_0, ota_1, otadata
    fanflash.py           check / backup / first / restore / app over a serial
                          adapter; backup_stock.sh, flash_first.sh,
                          restore_stock.sh and flash.sh call it
    tests/                fanflash.py's tests, against a fake esptool

The logic (MCU line protocol, FanController, clip upload, maintenance state
machine) is pure C++ in lib/ and runs on the computer:

    pio test -e native                                   from the repo root
    python3 -B -m unittest discover -s firmware/holofan/tests

## Build

    ./build.sh

Needs ESP-IDF at commit 11edebdbbe (release/v5.4, the build the stock fan
firmware used; README.md, "Building"). IDF_PATH defaults to ~/esp/esp-idf;
set IDF_TOOLS_PATH if your ESP-IDF tools are not in ~/.espressif. build.sh
warns when ESP-IDF is at another commit, checks that the image fits an OTA
slot (960 KiB) and that the shared mesh core makes no libatomic calls (the
ESP32-C2 has no atomic instructions); it fails if that check cannot run.

sdkconfig is generated from sdkconfig.defaults only when it does not exist.
build.sh warns when sdkconfig.defaults is newer than sdkconfig: delete
sdkconfig and build again to apply the changed defaults.

## First wired flash

README.md, "Connecting the fan" and "First flash", has the full procedure.
In short, with the fan in ROM download mode (GPIO9 held to GND at power-up)
and ESP-IDF's environment loaded (`. $IDF_PATH/export.sh`):

    python fanflash.py check  <port>                 read-only gate
    ./backup_stock.sh         <port> <backup-dir>    read all 2 MB twice
    ./flash_first.sh          <port> <backup-dir>    bootloader, table, otadata, app
    ./restore_stock.sh        <port> <backup-dir>    back to stock

flash_first.sh and restore_stock.sh refuse unless <backup-dir> holds a
verified backup of the chip on <port>, and so does flash.sh <port>
<backup-dir>. No command erases the flash. backup_stock.sh only reads.
flash_first.sh and flash.sh never erase or write the nvs partition
(0x9000-0xEFFF); fanflash.py refuses an image too large for its region.
restore_stock.sh writes the chip's own 2 MB backup back, NVS included: that
is what restoring stock means. flash.sh (app only, into ota_0) is for
recovery: after an OTA the fan may be booting ota_1, so prefer an OTA.
A backup directory that holds a chip's stock-<mac>.bin without its .json,
or the .json without the .bin, is refused by backup_stock.sh and by the
three flashing commands; the message says what to move. (These refusals are tested against the fake esptool
only.)

## Update over Wi-Fi

Keep a WCB switched on and in range: the new image must receive a mesh frame
within 30 s of booting, or the fan rolls back. The image of the last release
is ../../release/holofan.bin (release/manifest.json has its version and
SHA-256).

    curl -X POST -H 'Content-Type: application/octet-stream' \
         --data-binary @build/holofan.bin http://holofan.local/api/ota

## Clips over Wi-Fi (maintenance mode)

Users load clips with DroidNet Signal Booster (README.md, "Clips"); these
calls are for development:

    curl http://holofan.local/api/clips
    python3 tools/bench/clip_put.py 03-Rings.bin http://holofan.local 03-Rings.bin
    curl -X DELETE http://holofan.local/api/clips/03-Rings.bin

Clip names are NN-<chars>.bin; the fan pads a clip to a multiple of 28,800
bytes itself. A name that already exists is refused (409): delete it first.
Clips for this fan are 64x520x6 (tools/holofan_clip/clipgen.py).

## Console (UART0 = the programming header, 115200)

`help` lists the commands (docs/SERIAL_COMMANDS.md, "Fan console"). The mesh
is off until `mesh pw` sets a password; `mesh oct` and `mesh ch` take the
MAC octets and channel from your WCB mesh's configuration. Settings live in
NVS namespace "hlmesh"; the firmware writes only that namespace and never
erases NVS.

## 0.9.19: not yet tried on a fan

0.9.19 (code-review fixes) has passed the native and Python tests only. It
has not been built with ESP-IDF or run on a fan. The EXPECT column is what
the code is meant to do, not a result. Start with ./build.sh.

    STEP  WHAT                                      EXPECT
    ----  ----------------------------------------  ----------------------------------------
    F1    OTA with a WCB on and in range            "[ota] new image marked valid" once a
                                                    mesh frame has arrived (a WCB's
                                                    heartbeat: about every 10 s). From the
                                                    dome: check that one arrives in 30 s,
                                                    or a good image rolls back
    F2    OTA with every WCB off                    "[ota] ... rolling back" after 30 s;
                                                    #HLI shows the old version
    F3    maintenance and back, several times       on the mesh again each time; "[mesh]
                                                    radio is down; restarting it" means
                                                    the 5 s retry had to step in
    F4    upload a clip (PUT, and a session)        ends ok, not "noverdict"; GET
                                                    /api/trace shows the RT
    F5    DELETE /api/upload during "sending"       failed/abort; the name is not in GET
                                                    /api/clips afterwards
                                                    0.9.19 on a fan: FAILED twice, the
                                                    controller dropped the `u` sent 0.5 s
                                                    after RT; 0.9.20 retries it: PASS
                                                    twice (the second `u` took)
    F6    a card whose listing is over 1 KB:        the command after each is still
          #HLFC, #HLFT<NN>, console "mcu s"         answered right (no dropped or misread
                                                    line); #HLFS err=none
    F7    #HLFV3x, #HLFV02, #HLFPx, #HLFW10         ignored; #HLFV2, #HLFG1, #HLFT3 work
    F8    POST /api/ota with a file over 960 KiB    400 "length", connection closed at once
    F9    POST /api/upload ...&pre=575              400 "query"; pre=574 opens a session
    F10   during #HLFE: console "mesh name X"       "[mesh] refused: ..."; the same line
                                                    is saved once #HLFE has ended
    F11   console "mcu" with a line over 95         "[mcu] refused ..."; nothing sent to
          characters, or with four arguments        the MCU
    F12   three power cycles of 2-10 s              maintenance mode, as before. Two
                                                    cycles, console "mesh restart", 10 s,
                                                    one more cycle: no maintenance mode.
                                                    0.9.21: "[maint] starting up: joining
                                                    profile 1 in 18 s", then maintenance
                                                    at about 20 s after the third power-up
          0.9.21: a mesh #HLZX2 about 5 s after     "[maint] starting up: joining profile
          a power-up, then #HLFXget_setting         2 in .. s" at the WCB, again after the
          during the hold                           #HLFX; the fan joins at about 20 s
    F13   0.9.21, through a WCB (ota_fan.sh's       about 120 s after the IP: "[maint]
          wcbwatch.py path): #HLZX2, nobody         returning to mesh (no client came
          connects                                  within 120 s)"; then #HLFS answers
          #HLZX2, one curl /api/info, wait 180 s    /api/info still answers (a client
                                                    that came keeps the session)
          then no request for 10 min                "[maint] returning to mesh (no
                                                    request for 10 min)"
          a Sync, or an upload, that lasts more     completes; the fan stays in
          than 2 min after the IP                   maintenance until its done
          console "hl #HLZX2", nobody connects      still serving after 3 min (console
                                                    and power-cycle sessions: no limit)
          tools/bench/ota_fan.sh                    still OTAs (its 60 s poll covers a
                                                    20 s hold plus the join)

## 0.9.23: not yet tried on a fan

0.9.23 (no 32-clip limit: #HLFG<n> plays the nth clip of the card listing,
#HLFD's n= is the card's count, idx= is the place a listing read found,
#HLFT / #HLFG let the first listing finish and read it once more before
noslot / badindex, a place counts only from a read that begins at the
card's first clip, which for #HLFC's read and the one at the end of an
upload rests on the MCU answering a query only once it has printed a
listing before it (untried), and right after another listing read #HLFT /
#HLFG ask get_playinfo first instead of waiting 1 s, with their read still
checked against the card's first clip) has passed the native tests and
builds with ESP-IDF. It has not run on a fan.
The EXPECT column is what the code is meant to do, not a result. A card with
more than 32 clips (a listing over 1 KB) shows the most.

    STEP  WHAT                                      EXPECT
    ----  ----------------------------------------  ----------------------------------------
    G1    OTA from 0.9.22, then #HLI and #HLFQ      HoloFan 0.9.23; the boot line's "MCU
                                                    READY: N clips" is the card's count;
                                                    hwm=<mcu> not below 0.9.22's
    G2    #HLFD                                     n= the card's count (GET /api/clips in
                                                    maintenance, on a card it lists whole:
                                                    about 100 names), names from 1= in the
                                                    card's order, one mesh line
    G3    #HLFG<n> for the last clip on the card,   that clip plays; #HLFS err=none and
          and for one past the 32nd                 idx=<n>
    G4    #HLFG<count+1>, then #HLFT of a slot      nothing plays; err=badindex, then
          the card does not have                    err=noslot. Each reads the listing
                                                    twice, with a 1 s wait between: noslot
                                                    about 2 s plus one listing's time
                                                    later than on 0.9.22; badindex about
                                                    2.4 s plus two listings' time after
                                                    the command (0.9.22 answered it at
                                                    once, from its catalog)
    G5    #HLFT<NN> of the clip listed last;        it plays, idx= its place; after #HLFN
          then #HLFN, #HLFS, #HLFC, #HLFS           idx=0, after #HLFC its place again
    G6    F6 above (#HLFC, #HLFT, console "mcu s"   the command after each is still
          on a listing over 1 KB)                   answered right; #HLFS err=none
    G7    a clip list (L2)                          as on 0.9.22
    G8    #HLFC, then at once (within 1 s)          that clip plays, #HLFS err=none and
          #HLFG<n> for a clip past the 32nd; the    idx=<n>; or nothing plays and
          same right after an upload ends (its      err=badindex. Never another clip.
          refresh); then #HLFC and at once          #HLFT: its clip plays, idx= its
          #HLFT<NN> of a clip past the 32nd         place or 0, never another number.
          This also tries what #HLFC's read rests   #HLFD after #HLFC: 1= the card's
          on (untried): the MCU answers             first clip. Another 1=, clip or
          get_playinfo only once it has printed     number: the MCU may answer
          a listing. A listing that never pauses    get_playinfo mid-listing. A pause
          shows nothing of it.                      shows as #HLFD n= short of the
                                                    card's count after #HLFC
    G9    #HLFC, then at once (within 1 s)          the clip starts about as soon after
          #HLFT<NN>; the same as show control       #HLFT as on 0.9.22 (the fan asks
          sends it: power-up, READY, #HLFT. Time    get_playinfo first, no 1 s wait);
          the start against 0.9.22's                #HLFS idx= its place

## 0.9.22: not yet tried on a fan

0.9.22 (clip lists: #HLFH, #HLFF, #HLFI and the [list] lines;
docs/SERIAL_COMMANDS.md, "Clip lists") has passed the native tests and
builds with ESP-IDF. It has not run on a fan. The EXPECT column is what the
code is meant to do, not a result. Start with an OTA (F1): the boot line
says HoloFan 0.9.22, and the volume comes back after the OTA's reboot (the
0.9.21 records in RAM survived). Then a Sync, so DroidNet Signal Booster
records the new version. The fan is node 16. L3-L5 and L9 need a controller
that starts lists on the fan: the show control of DroidNet Signal Booster
("the show" and "the Booster" below).

    STEP  WHAT                                      EXPECT
    ----  ----------------------------------------  ----------------------------------------
    L1    #HLFQ, then #HLFS                         note hwm=<mcu>/<mesh>: under about 512
                                                    bytes free on the MCU task means its
                                                    stack grows by 512; #HLFS ends list=-
    L2    ;w16,#HLFH60 plus two entries, typed      [list] started, then a [list] clip per
          on a WCB; then #HLFI, #HLFS and #HLFF     change with try=1 and ms= under 280;
                                                    #HLFI answers playing ...; #HLFS shows
                                                    list=<p>/2; #HLFF gives ended
                                                    why=#HLFF and the clip keeps looping
    L3    two real lists started by the show,       count clean changes, old-clip
          filmed, at least 2 laps each (about       restarts, try=2, missed lines and any
          40-60 minutes in all)                     list that stops by itself; compare
                                                    with a film of the same lists timed by
                                                    the Booster; note late= and ms=
    L4    a person wins: a clip play and a volume   each ends the list (ended why=#HLFT,
          change from the Booster, and              why=#HLFV, ...); the Booster's show
          ;w16,#HLFT05 typed on another WCB         follows
    L5    restart the Booster that started the      the hologram keeps rotating; the
          list, mid-list                            Booster shows the list again within
                                                    about 10 s (it asks #HLFI)
    L6    lower the lift, and STOP, mid-list        no [list] line (both chips lose power)
          a list with a clip past the 32nd file     it plays (a list reads the full card
          on the card                               listing)
    L7    a 30-entry test list through a WCB        started n=30 (whether a WCB passes a
          (;w16, plus 187 characters)               192-character line is untried)
    L8    every "[fan] restarted" during the        resumed or ended why=reset follows
          lists above                               each; read hwm= again at the end
    L9    maintenance during a list: power the      "[maint] starting up: joining profile
          fan up with a list (the show, from a      2 in <s> s", and the list's clip lines
          lowered lift); in the fan's first 20 s    go on. At uptime 20 s "[list] ended
          send ;w16,#HLZX2                          id=<id> why=maintenance pos=<p>/<n>
                                                    lap=<l>" reaches the WCB before the
                                                    fan goes quiet; the session returns to
                                                    the mesh by itself (no client within
                                                    120 s)
          with one Wi-Fi profile p not set:         "[maint] refused: profile not set";
          #HLZX<p> during a list (both set: skip    the list goes on
          it; never clear a profile on a droid
          to make it)
    L10   every step above passed                   release/manifest.json
                                                    tested_on_hardware: true; publish
                                                    0.9.22

## Safety rules in the code

- `v` (SD card format) goes to the MCU only through the maintenance API's
  explicit POST /api/card/format?confirm=FORMAT-SD-CARD. buildLine() refuses
  any other command starting with `v`, and the mesh's raw #HLFX allowlist
  excludes v, u, w and y.
- Arguments with NUL, CR, LF, space, control or non-ASCII bytes are refused,
  so a name can never split the `cmd args\n` framing.
- GPIO8 and GPIO9 (boot straps) are never configured.
- The mesh TX power defaults to 8 dBm (#HLFO; docs/HOW_IT_WORKS.md,
  section 7); maintenance mode always uses 20 dBm.
