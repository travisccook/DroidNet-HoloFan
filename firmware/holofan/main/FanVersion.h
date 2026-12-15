#ifndef FAN_VERSION_H
#define FAN_VERSION_H
#define HOLOFAN_VERSION "0.9.27"     // 0.9.26 and 0.9.23 together; 0.9.26 the fan starts in loop one; 0.9.25 a clip listing that brings no name is asked again (at connect, #HLFT, #HLFG); 0.9.24 the fan starts at volume 1 and warns above it; 0.9.23 no 32-clip catalog: #HLFG<n> reads the card listing (any n the card has), #HLFD n= is the true count, idx= a listing read's position, #HLFT/#HLFG read the listing once more before noslot/badindex; 0.9.22 clip lists the fan times itself (#HLFH, #HLFF, #HLFI, [list] lines), list= in #HLFS, hwm= in #HLFQ; 0.9.21 a restart is reported unprompted to the last WCB, with its reset reason ("[fan] restarted (rst=N)"; the boot line ends "; rst=N"), no maintenance join before uptime 20 s (an earlier request is held), and a maintenance session a WCB started that nobody uses returns to the mesh (no client in 120 s, no new connection for 10 min); 0.9.20 cleanup retries a dropped delete after a failed upload; 0.9.19 code-review fixes (upload verdict, settle after long listings, OTA validity, strict #HLF parsing)
#define HOLOFAN_HWREV   "ESP32C2"
#define HOLOFAN_CAPS    "holo.play"
#endif
