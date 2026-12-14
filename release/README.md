# HoloFan firmware release

Version 0.9.23, built from commit 950d4ad with firmware/holofan/build.sh (ESP-IDF 11edebdbbe, release/v5.4).
Not yet run on a fan: it has passed the native tests and builds, nothing
more. The last image whose results on a fan are written down here is
0.9.20 (commit 3c7af72); 0.9.22's are not yet.

    manifest.json    version, commit, and each file's name, size and SHA-256
    holofan.bin      the application image: the one to send over Wi-Fi

manifest.json is the file for a program to read: it names the OTA image
(files.ota.file) and gives its size and SHA-256 to check before sending.

## What's new in 0.9.23

Not yet run on a fan.

- The fan no longer keeps a list of 32 clip names. It reads the card's
  listing each time it needs a name.
- #HLFG<n> plays the nth clip for any n the card has (1-999). Up to
  0.9.22 it stopped at 32.
- #HLFS idx= shows the clip's place on the card past the 32nd clip too.
- #HLFD's n= is the true number of clips on the card. As many names as
  fit one mesh line follow it.
- A place on the card (#HLFG's n, idx=, #HLFD's n=) counts only from a
  read of the listing that begins at the card's first clip. Should the
  MCU pause partway through its listing, the rest of it comes first in
  the fan's next read, which would count from a clip further down. When
  the fan cannot be sure a read began at the first clip, #HLFG plays
  nothing (err=badindex) rather than another clip, and #HLFT still plays
  its clip, with idx=0. The check takes it that the MCU answers a
  question only once it has finished printing the listing before it: not
  yet tried.
- When the first read of the listing lacks the clip, or does not begin at
  the card's first clip, #HLFG reads the listing once more. #HLFT reads it
  again when the first read lacks its clip, or when that read cannot be
  trusted and has the clip only as its first name or in a last line a
  pause cut short; any other clip it found plays at once, with idx=0 when
  its place is not sure. So err=noslot and badindex come about 2.35 s
  after the command, plus the time two reads of the card's listing take,
  and at least 1.6 s more when the MCU does not answer the question the
  fan asks first (next item).
- #HLFT and #HLFG right after another read of the listing (a power-up,
  then #HLFT; #HLFC, then #HLFG at once) first ask the MCU what is
  playing. When it answers, the listing is read at once, so the clip
  starts about as soon as in 0.9.22. The answer only spares the wait: the
  read is still checked against the card's first clip, so an MCU that
  answers while it is still printing its listing never gets another clip
  from #HLFG (the one asked for after a second read, or err=badindex). If
  the fan does not know the card's first clip yet (after an upload whose
  read of the card got no answer, say), #HLFG gives err=badindex until the
  fan's next check of what is playing (every 3 s). When the MCU does not
  answer, the fan waits until the MCU has been quiet for 1 s; if it is
  still printing after 3 s, nothing is sent and #HLFS shows err=timeout.
- #HLFC, and the fan's read of the card at the end of an upload, first
  ask the MCU what is playing (a second time if it does not answer). When
  their read of the listing cannot be trusted, #HLFD keeps n= and the
  names from before, and #HLFS shows err=timeout and idx=0.
- When the MCU sends no listing at all, #HLFG gives err=timeout (up to
  0.9.22 an empty card gave badindex).
- The fan keeps about 5.6 KB more RAM free.
- In maintenance mode, the clip list (GET /api/clips) still stops at
  about 100 names.
- Everything else works as in 0.9.22.

The details are in docs/SERIAL_COMMANDS.md (#HLFG, #HLFT, #HLFS, #HLFD).

## What's new in 0.9.22

Results on a fan not yet written down here.

- The fan can play a clip list by itself, when DroidNet Signal Booster
  asks it to. The list gives the slots and each clip's length. The fan
  times each change from that length and starts the next clip itself.
- The fan reports each clip it starts to DroidNet, so DroidNet knows what
  is playing.
- Any fan command you send ends the list at once, before the command
  runs, so your command always wins. The clip playing keeps looping. Reads
  (#HLFS, #HLFD, #HLFQ, #HLFI) don't end it.
- #HLFS ends with list=: the entry playing and the list's length, or -
  when no list plays.
- #HLFQ shows hwm=: the least free stack each of the fan's two tasks has
  had since boot, in bytes.
- Nothing changes for a fan that is never sent a list.

The commands are #HLFH (start), #HLFF (stop) and #HLFI (ask):
docs/SERIAL_COMMANDS.md, "Clip lists".

This image also has 0.9.21's changes, not yet written down as tried on a fan either:

- After a restart, the fan tells the WCB that last sent it a command that
  it restarted, and why ("[fan] restarted (rst=N)").
- It starts no maintenance join in its first 20 s after a boot. An earlier
  request waits, and the fan says so.
- A maintenance session that #HLZX started goes back to the mesh by itself
  when nothing connects within 2 minutes, or nothing new connects for 10
  minutes. Start the update soon after the fan answers. A session started
  with power cycles or from the console waits for you.

## Updating over Wi-Fi

Keep a WCB switched on and in range while you update: the new image must receive a mesh frame within 30 s of booting, or the node rolls back to the previous image.

Put the node in maintenance mode, then:

    curl -X POST -H 'Content-Type: application/octet-stream' \
         --data-binary @release/holofan.bin http://holofan.local/api/ota

docs/MAINTENANCE_API.md has the whole procedure and the rollback rule.

## First wired flash

Not from this folder: a stock fan needs its backup checked first. Build in
the repository and use firmware/holofan/flash_first.sh.

## Making a release

Build on a clean checkout, copy the images here under the same names,
and update manifest.json (version, commit, sizes, SHA-256) in the same
commit. The binaries hold the build machine's paths as text, so build in a
directory whose path says nothing private, and run
`python3 tools/check_private.py` before committing.
