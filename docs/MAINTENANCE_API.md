# Maintenance mode HTTP API (contract for DroidNet and other uploaders)

Shared by DroidNet-HoloLifter and DroidNet-HoloFan; the fan-only parts (clips,
uploads) apply to the fan. Both nodes implement it. This is the only way to
update either board after its one wired flash.

## Entering maintenance mode

1. Store a Wi-Fi profile on the node (once): over the mesh with
   #HLZKS<p>=<ssid> and #HLZKP<p>=<passphrase> (p = 1 home, 2 DroidNet; or
   in hex, docs/SERIAL_COMMANDS.md),
   or on the HoloLifter's USB console with "mesh ssid" / "mesh pass".
2. Send #HLZX<p> to the node (e.g. ;wHoloLifter,#HLZX2\r on a WCB), or
   "mesh maint <p>" on the HoloLifter's USB console.
3. The node leaves the mesh, joins the network and, once it has an IP
   address, announces itself over mDNS as <alias lower-cased, with _ and . turned into ->.local
   (hololifter.local, holofan.local) with an _http._tcp service on port 80.

HoloFan only, without the mesh: power-cycle the fan three times in a row,
each time on for 2-10 s (e.g. #HLF0 / #HLF1 on the HoloLifter's relay). The
third boot enters maintenance on profile 1 (profile 2 if 1 is unset). Only
power-on resets count, so brown-outs and software reboots never trigger it.
Any boot that stays up for 10 s starts the count again (0.9.19: whatever its
reset reason; before, only a power-on boot cleared it. Host-tested; not yet
tried on a fan).
The fan's UART0 console also takes "mesh maint <p>".

HoloFan 0.9.21 only: the fan starts no join in its first 20 s after a boot
(a join a few seconds after power-up was followed by an ESP restart once;
docs/HOW_IT_WORKS.md, section 7). A request that comes earlier (#HLZX,
"mesh maint", the third power cycle) is held, and the fan says so (on its
console, and on RTERM to the WCB that last sent it a command):

    [maint] starting up: joining profile <p> in <s> s

s is the time left, rounded up (at least 1). The fan stays on the mesh
during the hold and runs the commands sent to it, and every #HLF/#HLZ
command it is sent repeats that line with the seconds left. At 20 s it
enters maintenance as above. A newer request during the hold replaces the
held one, so only the last runs, except a held power-cycle entry, which
nothing replaces. The power-cycle entry therefore starts at about 20 s
after the third power-up, not 2 s.

On a fan in 0.9.22: a #HLZX about 5 s after a power-up got "[maint]
starting up: joining profile 2 in 14 s", the fan stayed on the mesh (a
clip list's lines kept coming) and joined at 20 s; five Syncs asked for 5 s
after power-up each waited, then finished on the first try. Host-tested
only: the console and power-cycle requests, the line repeated after a
command, a newer request replacing a held one, and the refusals at 20 s.

HoloFan 0.9.12: the fan plays at volume 1 while it is in maintenance, where
Wi-Fi transmits at full power. The volume it had comes back 5 s after the
fan is on the mesh again, and 8 s after the boot when maintenance ended in
the reboot of an OTA; a volume not known beforehand stays at 1 (0.9.24). A
power cycle in maintenance leaves the fan at its start volume, 1 (3 before
0.9.24).

Refusals (the node stays on the mesh): profile has no SSID; already in
maintenance; HoloLifter only: the lift is moving; HoloFan only: a #HLFY
test is running, the #HLFE sag meter is running, or the fan's Wi-Fi station
could not be set up at boot ("Wi-Fi station not available").
HoloFan 0.9.21 only: a held request is checked against those last three when
it comes and again when it runs; any refusal at 20 s goes to the WCB that
sent the held #HLZX.

While in maintenance the HoloLifter's motor driver is disabled; its limit
switches, e-stop and USB console keep running. The node is off the mesh:
commands sent to it are lost, and WCBs mark it offline after about 55 s.

Commands sent to the node after #HLZX in the same burst are not run, and are
dropped when the node leaves the mesh (HoloFan 0.9.21: during a start-up
hold they run). On return to the mesh the HoloLifter
re-enables its motor driver, unless #HLOF or the console's "disable" had
switched it off before (1.0.2; earlier versions always re-enabled it; not
yet tried on a lift); if a move was commanded while it was away (for
example a USB 'up'), the lift is stopped first, which, like any stop, also
cuts the holofan relay. Wi-Fi auto-reconnect is switched off on return so
the radio stays on the mesh channel.

## Leaving maintenance mode

The node returns to the mesh (3 boot announces, heartbeat, WDP adverts) on:

- POST /api/done;
- no IP address within 20 s of starting to join;
- the Wi-Fi link down for 20 s while serving;
- a power cycle;
- HoloFan 0.9.21 only: nobody using a session that a WCB started (below).

HoloFan 0.9.28: a session that uploaded or deleted a clip rereads the card
once, as #HLFC does, when the fan is back on the mesh. Before 0.9.28 that
reread ran right after each upload or delete and held the MCU for several
seconds, so the next request (DroidNet's GET /api/clips) waited past its 5 s
socket timeout. The clip routes themselves list the card as before.

HoloFan 0.9.21 only: a restart also ends maintenance, and the fan tells the
WCB that last commanded it: "[fan] restarted (rst=N), in maintenance", or
"[fan] restarted after an OTA or restart (rst=3)" after the reboot that ends
an OTA (docs/SERIAL_COMMANDS.md). Not yet tried on a fan.

HoloFan 0.9.21 only: a session that #HLZX from a WCB started goes back to
the mesh by itself when nobody uses it, and says why, on the fan's console
and on RTERM to that WCB (on a fan in 0.9.22: the 120 s return, twice, and
a 29-minute Sync that kept its session; the 10 min return and the console
and power-cycle sessions are host-tested only):

- no client connects within 120 s of the HTTP server starting (the fan got
  its IP address):

      [maint] returning to mesh (no client came within 120 s)

- a client has connected, and then no new connection comes for 10 min:

      [maint] returning to mesh (no request for 10 min)

Neither happens while a resumable upload session runs (prefill or
sending) or while a request body is being received (POST /api/ota, PUT
/api/clips/<name>); the 10 min then count from its end. The fan counts
TCP connections, not requests: a client that sends all its requests over
one kept-alive connection must open a new connection at least every 10 min
(DroidNet opens one for every call; an upload's chunks share one, and the
upload session covers them). Both lines contain "returning to mesh", as
every other return does. A session the fan started itself (its console's
"mesh maint" or "hl #HLZX", or three power cycles) has no such limit, and
neither has the HoloLifter: they end only as listed above.

The node rejoins with the mesh settings it booted with (changed ones still
wait for a reboot). If the mesh radio does not start on return, the node
tries again every 5 s; before HoloLifter 1.0.2 / HoloFan 0.9.19 it stayed
off the mesh until a power cycle. (Not yet tried on a node.)

## Endpoints (port 80, no authentication)

    GET  /api/info
         200 {"node":"HoloLifter","fw":"2.0.0","slot":"app0","mode":"maint","spi":false}
             (the HoloFan reports "spi":true: it has the clip routes, plus
              "heap" free heap bytes, "hmin" the lowest free heap since boot
              (0.8.5) and "blk" largest free DMA block)
             HoloFan "last": the last clip operation (PUT, DEL, FMT), for
             bench diagnostics. After a PUT:
               PUT <name> <err> f=.. b=.. crc=.. wmax=.. igmax=.. fl=../../.. win=.. low=..
                   it=.. us=.. first=.. gap=.. worst=.. hiw=.. spi=..k/..
                   rx=..
             where
               f       SPI frames (1440 bytes) sent to the LED/SD controller
               b       body bytes received, then '-' complete, 'e' read
                       error, 's' stalled out, 'f' flash error
               crc     CRC32 (zlib) of every byte sent over SPI, the zero
                       padding included: equals zlib.crc32 of the clip padded
                       with zeros to a multiple of 28800 (since 0.7.2)
               wmax    longest 20-frame window, ms: its first frame to its
                       last (since 0.8.1)
               igmax   longest gap between windows, ms: the last frame
                       of one to the first of the next (since 0.8.1)
               fl      staging flash: total erase ms / total write ms /
                       longest single flash call ms (since 0.7.2)
               win     20-frame windows acknowledged on GPIO18
               low, it, us   the last window's GPIO18 wait: LOW samples (100
                       = ok), samples taken, microseconds
               first   ms from the start of the upload to the first frame
               gap     longest pause between two frames inside the window
                       that was open at the end (0 after a full upload)
               worst   longest pause between two frames, ms
               hiw     frames that first waited for GPIO18 HIGH (the
                       controller still busy with an earlier window; since
                       0.7.2)
               spi     the SPI clock as the driver set it, in kHz, and its
                       source, pll or xtal (e.g. spi=40000k/pll; since 0.7.2;
                       see PUT ?mhz=&clk=)
               rx      the controller's last bytes, made printable
             HoloFan "wifi" (since 0.8.0):
               {"rssi":<dBm>,"ch":<channel>,"bssid":"xx:xx:xx:xx:xx:xx",
                "ps":<n>,"txp":<n>,"disc":<n>,"reason":<code>}
               rssi, ch  the access point as the fan hears it now (null
                         while not associated)
               bssid     that access point's MAC address, lower-case hex.
                         It identifies a home network: keep it out of
                         anything you publish
               ps        the Wi-Fi power-save mode (esp_wifi wifi_ps_type_t;
                         0 = none)
               txp       the radio's maximum transmit power, in units of
                         0.25 dBm (80 = 20 dBm)
               bssid, ps and txp are present only while associated
               disc      Wi-Fi disconnects since maintenance started
               reason    the last disconnect's reason code (esp_wifi
                         wifi_err_reason_t)
             After a resumable upload "last" starts with UPL, has the same
             b= crc= wmax= igmax= fl= fields (wmax/igmax: since 0.8.1;
             stg=<B/s> right after igmax: since 0.8.2, the staging rate
             before the first frame went out, i.e. bytes staged by the
             first pop over the time from session open to it) and adds:
               req=.. recon=.. dup=.. gap=.. stall=.. quiet=.. ringmin=..
               rssi=<min>/<max> disc=.. stack=..
             (see "Resumable upload" below), and the body end codes gain
             'd' (the buffer ran dry) and 'a' (aborted).

    POST /api/ota
         body: the raw application image (the .bin PlatformIO / idf.py builds,
               NOT a merged image with bootloader); Content-Length required;
               Content-Type must not be multipart (use application/octet-stream)
         200 {"ok":true}            image verified and staged; the node reboots
         A WCB must be switched on and in range for the reboot that
         follows: the new image has to receive a mesh frame within 30 s, or
         the node rolls back ("After an OTA" below). A program that sends an
         update should say so to its user first.
         400 {"ok":false,"err":"length"}
         500 {"ok":false,"err":"<reason>"}   nothing changed, still serving

    POST /api/done
         200 {"ok":true}            the node returns to the mesh

    HoloFan only:
    GET    /api/clips
           200 [{"name":"02-Name.bin"}, ...]      every name on the SD card
               that fits the fan's 4 KB listing buffer: about 100 names of
               up to 38 characters (computed; untested with that many
               clips). A longer listing is cut there, and an empty or
               failed listing reads as 200 [] (no clips). DELETE and the
               "exists" check of both uploads read the same listing: a
               clip past the cut is 404 "notfound" for DELETE (force=1
               still sends the delete) and is not seen as existing.
           503 {"ok":false,"err":"nomcu"|"busy"}
    PUT    /api/clips/<name>[?mhz=<10|20|40>&clk=<pll|xtal>]
           body: the clip bytes (Content-Length required; the fan pads to
                 a multiple of 28800 itself); name NN-<chars>.bin, may be
                 percent-encoded in the URL; no '/', '\' or ':'
                 Size: 1 to 134,217,728 bytes (128 MiB, CLIP_MAX_BYTES in
                 the firmware; the same cap holds for size= and off= of the
                 resumable upload). Outside it: 400 "length". Untested
                 near the cap: the largest clip uploaded on the bench is
                 4,377,600 bytes.
           query (optional, since 0.7.2; for single-variable bench tests):
                 the SPI clock of this upload only
                   mhz   10, 20 or 40 (MHz); default 40
                   clk   pll (PLL_F40M, the IDF default) or xtal (the
                         40 MHz crystal, as the stock firmware);
                         default pll
                 Either, both (any order) or none; the next PUT without
                 them is back to 40 MHz from pll (the clock of every
                 upload before 0.7.2). Values exactly as above (lower
                 case, no percent-encoding); anything else, an unknown or
                 repeated key, or an empty pair is a 400 "query" and
                 nothing reaches the LED/SD controller. "last" shows the
                 clock the driver actually set (spi=).
           The fan first buffers up to 855,360 bytes of the body (594
           frames; computed from the ring's size) in flash (its
           spare firmware slot) before it starts writing to the SD card, so
           expect no reply for the whole transfer; Wi-Fi stalls of up to
           about a minute are survived; a dropped connection loses the upload.
           From the dome use the resumable upload below.
           200 {"ok":true,"size":<bytes>}
           400 {"ok":false,"err":"name"|"length"|"query"}
           409 {"ok":false,"err":"exists"}        delete it first
           409 {"ok":false,"err":"upload"}     a resumable upload is running
           500 {"ok":false,"err":"cf"|"rf"|"sync"|"spi"|"recv"|"noverdict"|"nomem"|"flash","partial":<bool>}
               partial true: a half-written file may remain; DELETE it
               noverdict: no RT / RF from the controller within 10 s of
               the last frame. 0.9.19 also finds a verdict that arrived
               together with the controller's output for the last frame,
               which earlier versions could miss, and lets the controller
               go quiet before it deletes a failed upload's partial file
               (both host-tested; not yet tried on a fan).
           503 as GET, or {"ok":false,"err":"verify"}: a fresh firmware
               image is still proving itself (about 30 s after an OTA)
           Every PUT error closes the connection after the reply.
           An upload erases the fan's previous firmware image (kept in the
           spare slot after an OTA); the running image is unaffected.
    POST   /api/card/format?confirm=FORMAT-SD-CARD
           erases the SD card (every clip). 200 {"ok":true,"clips":[]};
           400 {"ok":false,"err":"confirm"} without the exact token
    DELETE /api/clips/<name>[?force=1]
           takes about 5-9 s: the fan lists the card, sends the delete,
           waits 3 s (the MCU never confirms it) and lists again; up to
           about 20 s when the MCU is busy, because an empty or cut-off
           listing is asked for again, up to 3 times (HoloFan 0.9.15).
           Give it a 30 s timeout, and after a timeout list the clips
           (GET /api/clips) before trying again.
           force=1: do not look for the name in the listing first; send the
           delete anyway. For the partial file of an upload that ended
           while the fan was away (see "Client algorithm"), which the
           listing may not show. 200 then only means that the name is not
           in the listing afterwards, and there is no 404. Any other
           value, or no force, is the normal delete.
           200 {"ok":true}             gone from a full listing
           400 {"ok":false,"err":"name"}
           404 {"ok":false,"err":"notfound"}
           500 {"ok":false,"err":"still","partial":true}
                                       still listed, or no full listing came
                                       back to confirm it (0.9.15)
           503 as GET
    GET    /api/trace
           200 text/plain: the fan's conversation with its LED/SD
           controller during the last clip operation that took the
           controller (upload, delete, format, list), for bench
           diagnostics. At most 1,536 bytes are kept. Bytes outside
           0x20-0x7E other than line feeds are shown as \xNN. Empty before
           the first such operation.

    The clip routes do not check the mode: they work whenever the fan's
    HTTP server runs (today: in maintenance mode, the only time the fan has
    an IP address). One request is served at a time; an upload from the
    dome runs at about 15-25 KB/s, so a 2 MB clip takes a couple of minutes.

## Resumable upload (HoloFan 0.8.0)

For links that drop. The fan buffers up to 855,360 bytes of the clip (594
frames; 0.9.18) in
flash and keeps feeding its LED/SD controller from that buffer while the
client reconnects. One session at a time.

    The controller's timing rule (bench 2026-10-07): it takes the clip in
    whole 20-frame windows and aborts the transfer when SPI data stops for
    more than about 3-5 s anywhere. So windows must arrive whole and at
    most about 3 s apart. Wi-Fi from the dome stalls for seconds to
    minutes, so the fan holds a reserve and spends it at the controller's
    pace.

    Pacing (0.8.2): the default pace is reserve. Before sending starts the
    fan buffers the ring minus one window (574 frames, about 827 KB; knob
    pre) and then creates the file. While the body is still arriving it
    sends a window (20 frames back to back) only when 20 frames are
    buffered AND (the ring is full OR keep ms (default 3000) have passed
    since the previous window's last frame): windows every 3 s, never a
    partial one, no trickle. With a full ring the reserve covers 29 whole
    windows x 3 s = about 87 s of Wi-Fi outage (computed from the 594-frame
    ring; not measured). Once the body is
    complete everything goes out at once. The session fails fast
    ("recv", body end 'd') when no frame has gone out for dry ms (default
    4000 for reserve), because the controller would have aborted by then.
    Link requirement: for a clip larger than the ring the client must
    average at least about 9 KB/s (a window every 3 s is 9.6 KB/s;
    the reserve covers the difference for a while); below that the reserve
    drains and the session ends 'd'. Before the first window the
    10-minute idle rule applies instead.
    Clients: resolve the fan's name ONCE (IPv4) and reuse the address.
    On macOS getaddrinfo("holofan.local") takes about 5 s (it waits for an
    AAAA answer the fan's mDNS never gives); paying that per connection
    cut uploads to about 2.6 KB/s (bench 2026-10-07). After any stall,
    reconnect at once (about 5 s socket timeout): a fresh connection
    recovers faster than TCP back-off on the old one, and the fan gives up
    a silent chunk after 3 s.
    Connections (0.8.5): the fan serves at most 3 HTTP connections (2 more
    may wait; a new one closes the least recently used), each with a
    2,440-byte TCP receive window (0.9.16; 4,288 bytes before), and has 6 static + 10 dynamic Wi-Fi RX
    buffers (0.8.6). That keeps the heap above ~5 KB during a session:
    before 0.8.5 queued connections used it up and the fan stopped
    receiving (still associated) until the session ended. Use one
    keep-alive connection for the PUTs and at most one more for progress
    GETs. From the dome a connection carries about 15-35 KB/s.
    Window gate (0.8.7): while a window waits for the controller's ack (a
    ~50 us LOW on GPIO18) the fan does not write chunk bytes to flash: a
    flash erase stops the chip (about 37 ms for a 4 KB sector, about 95 ms
    for the 64 KB blocks 0.9.18 erases; the firmware's bench figures) and
    the ack was missed (session failed "sync"). A PUT therefore waits while each window is sent and
    acknowledged: normally tens of ms, up to a few seconds when the
    controller is slow to ack (its own SD write); clients see nothing else.
    pace=burst (0.8.1: windows as soon as 20 frames are buffered, igap
    apart, no reserve; dry default 30000) remains for experiments.
    pace=trickle (0.8.0: one frame per second) is refused since 0.9.1 (400
    "query"): the controller rejects windows spread over seconds, and a
    trickle waited inside a window while the window gate kept the chunk
    handler, and with it the whole HTTP server, blocked. igap and (for
    reserve) keep must be below dry (else 400 "query"). 0.8.2 also turns Wi-Fi A-MPDU RX off, so the access point
    sends single frames (the rotor's antenna loses long aggregates).

    POST   /api/upload?name=<NN-x.bin>&size=<bytes>[&mhz=<10|20|40>&clk=<pll|xtal>]
                                    [&pace=<reserve|burst>&keep=<ms>&igap=<ms>&pre=<frames>&dry=<ms>]
                                    [&dark=<0|1>]
           Opens a session. name and size as for PUT /api/clips/<name>
           (name percent-encoded). A POST with the same name and size while
           that session runs returns it again (safe to retry).
           Timing knobs (since 0.8.1; each optional, at most once; a bad
           or repeated value is 400 "query"):
             pace  reserve (default since 0.8.2): whole windows, keep ms
                   apart while the body arrives (see Pacing). burst: send
                   each 20-frame window back to back once a whole window
                   is buffered. (trickle: refused since 0.9.1.)
             keep  1000..10000 ms (default 3000; reserve only; must be
                   below dry): least time between one window's last frame
                   and the next window's first unless the ring is full.
             igap  0..60000 ms (default 0; must be below dry): least time between one window's
                   last frame and the next window's first (burst only).
             pre   20..574 frames (default 0 = 574, the ring minus one
                   window): buffered before the file is created and
                   sending starts. More than 574 is a 400 "query" since 0.9.19 (older
                   firmware took up to 617; 0.9.18 counted more than 574
                   as 574). The refusal is host-tested; not yet tried on
                   a fan.
             dry   1000..600000 ms (default 4000 for reserve, 30000 for
                   burst): the session fails
                   ("recv", body end 'd') when no frame has gone to the
                   controller for this long while the body is incomplete.
             dark  0 (default) or 1 (0.9.8): before pausing for the upload,
                   play 99-Black.bin if the card has it (dark and silent),
                   else set brightness 1. Note: a 99-Black.bin on the card
                   also plays (2 s of black) in loop all and with next/prev.
           After every clip lease that touched the controller (upload,
           delete, format; not a list) the fan puts back what the
           controller changed: volume (at most 2), loop mode (if known),
           brightness, then the clip: in loop all a playing fan is left
           alone; otherwise the clip that was playing starts again (or is
           shown paused) if a fresh listing still has it. A mesh command
           after the lease wins over the restore of what it sets; the
           restore is dropped after 60 s. RTERM "[mcu] after a clip lease:
           <what changed>; restored ..." (in maintenance: "[mcu] while off
           the mesh: ..." at the first command back on the mesh).
           200 {"ok":true,"id":<n>,"staged":<bytes>,"size":<bytes>}
           400 {"ok":false,"err":"name"|"length"|"query"}
           409 {"ok":false,"err":"exists"}           delete it first
           409 {"ok":false,"err":"busy","name":"..","state":".."}
           500 {"ok":false,"err":"nomem"|"flash"}
           503 {"ok":false,"err":"nomcu"|"busy"|"verify"}
    PUT    /api/upload?id=<n>&off=<bytes>
           body: the clip's bytes from offset off (Content-Length
           required; any length; 32 KB recommended). off may be below
           staged (the overlap is dropped) but not above it.
           200 {"ok":true,"staged":<bytes>}
           400 {"ok":false,"err":"length"|"query"}   past the size, bad query
           404 {"ok":false,"err":"id"}               no such session
           408 {"ok":false,"err":"recv","staged":<bytes>}   nothing for 3 s,
               or no ring space for 3 s (the ring can fill while the
               controller creates the file): resume from staged
           409 {"ok":false,"err":"offset","staged":<bytes>}
           409 {"ok":false,"err":"state","state":"..","staged":<bytes>}
           Every reply but 200 closes the connection. Bytes received before
           a connection dies stay staged.
    GET    /api/upload
           200 {"state":"none"|"prefill"|"sending"|"ok"|"failed","id":..,
                "name":"..","size":..,"staged":..,"ring":<frames buffered>,
                "sent":<body frames sent>,"err":"..","partial":<bool>,
                "link":{"req":..,"recon":..,"dup":..,"gap":..,"stall":..,
                        "quiet":<ms>,"ringmin":<frames>,"stg":<B/s>,
                        "rssi":[min,max],
                        "disc":..,"stack":<bytes>,
                        "heap":<bytes>,"hmin":<bytes>},
                "pace":{"mode":"reserve"|"burst","igap":<ms>,
                        "keep":<ms>,"pre":<frames>,"dry":<ms>}}
           prefill: buffering, nothing on the SD card yet. sending: the
           controller has the file. A finished session stays readable
           until the next POST or a reboot ("none").
    DELETE /api/upload[?id=<n>]
           Abort. 200 {"ok":true,"state":".."}; the session then ends as
           failed/abort and the partial file is deleted. The fan still
           sends the controller the rest of the declared size (zeros), so
           the controller ends the transfer, then deletes the file. On a
           fan (0.9.19, 2026-11-25) the controller dropped that delete,
           sent 0.5 s after its RT, and the file stayed (partial true);
           0.9.20 sends the delete again, up to 3 times, while the file is
           still listed (on a fan 2026-11-25: the first delete was
           dropped again, the second took; twice).
           400 {"ok":false,"err":"query"}   an id that is not 1..2147483647,
               a repeated id, any other key, or an empty pair
           404 {"ok":false,"err":"id"}

    How a session fails: no bytes for 10 minutes before sending starts
    (recv, b=..s); once sending, no frame sent for `dry` ms (default 4000 for reserve, 30000 otherwise)
    while the clip is incomplete (recv, b=..d); DELETE (abort); a flash error (flash); the
    controller's errors as for PUT (cf, rf, sync, spi, noverdict); the MCU
    link busy for 30 s (busy).

    While a session is in prefill or sending: PUT and DELETE
    /api/clips/<name>, POST /api/card/format, POST /api/ota and POST
    /api/done answer 409 {"ok":false,"err":"upload"}; GET /api/clips
    answers 503 busy. Maintenance mode does not end on link loss while a
    session runs (it rejoins).

    Client algorithm (tools/bench/clip_put.py; DroidNet should do the same):
    1. POST until it answers (it is idempotent). exists or busy: stop.
    2. PUT from staged on a keep-alive connection with a ~5 s socket
       timeout. On any error, timeout, 408 or 409 offset: drop the
       connection, wait 1 s, GET /api/upload until it answers and continue
       from its staged. 404 id, or state none / another id: the fan
       rebooted; a partial file may remain (DELETE
       /api/clips/<name>?force=1), start again.
    3. When staged == size, poll GET every 2 s until ok or failed.
    The fan advertises a 300-byte TCP MSS (0.9.16; 536 from 0.8.0), so
    no client-side segment tuning is needed. Frames to the spinning
    antenna are lost by length, and the length that still arrives moves
    from minute to minute; 536-byte segments sat on that edge. Bench
    2026-11-13, one 4,377,600-byte clip from a Raspberry Pi on the same
    access point, fan in the dome: 0.9.16 146 s and 141 s with no
    reconnects, 0.9.15 478 s with 41 reconnects. An OTA of the app image
    took 17-30 s on 0.9.16 against 43-116 s before.
    0.9.18 erases the buffer's flash in 64 KB blocks while nothing is in
    flight (when the session opens, and after each window has gone to the
    controller) instead of in 4 KB sectors as the data arrives. Same
    bench, runs alternated on one build: 95-123 s with block erases
    (5 runs), 152-174 s with sector erases (7 runs). Opening a session
    takes up to about 1.4 s longer.

Example with curl:

    curl http://hololifter.local/api/info
    curl -X POST -H 'Content-Type: application/octet-stream' \
         --data-binary @.pio/build/esp32thing_plus/firmware.bin \
         http://hololifter.local/api/ota
    curl -X POST http://hololifter.local/api/done

    curl http://holofan.local/api/clips
    curl -X PUT -H 'Content-Type: application/octet-stream' \
         --data-binary @99-Test.bin http://holofan.local/api/clips/99-Test.bin
    curl -X PUT -H 'Content-Type: application/octet-stream' \
         --data-binary @99-Test.bin \
         'http://holofan.local/api/clips/99-Test.bin?mhz=10&clk=xtal'
    curl -X DELETE http://holofan.local/api/clips/99-Test.bin

    python3 tools/bench/clip_put.py 03-Rings.bin http://holofan.local 03-Rings.bin
    python3 tools/bench/clip_put.py --abort http://holofan.local

## After an OTA: automatic rollback

Keep a WCB switched on and in range for every update.

The new image boots in the bootloader's PENDING_VERIFY state. It keeps
itself only if, within 30 s, it reaches the mesh: it must receive a frame
from another node of the mesh (a WCB sends a heartbeat about every 10 s), so
update with a WCB switched on. Before HoloLifter 1.0.2 / HoloFan 0.9.19 a
radio that had merely started counted, which kept an image that could not
hear the mesh. (The new rule is not yet tried on a node: an OTA with a WCB
in range must be kept, one with no WCB in range must roll back. The fan does not require
its LED/SD controller to answer: a silent controller must not block the
update that fixes it.) Otherwise it rolls back to the previous image on its own.
A node with no mesh password configured is not rolled back for that reason.

An OTA error reply that leaves part of the body unread (400 length, 500
from the write or the receive) closes the connection after the reply
(HoloFan 0.9.19; not yet tried on a fan), as every clip PUT error does.

## Security

No authentication: anyone on the home or DroidNet network can upload firmware
or delete clips while a node is in maintenance mode. Mitigation: maintenance
mode is entered only on command and ends on done, link loss or power cycle.
