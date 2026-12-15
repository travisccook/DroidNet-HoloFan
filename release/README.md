# HoloFan firmware release

Version 0.9.22, built from commit 38337dd with firmware/holofan/build.sh (ESP-IDF 11edebdbbe, release/v5.4).
This image ran on a fan in the owner's droid on 2026-12-14, updated over
Wi-Fi from 0.9.20. firmware/holofan/README.md ("0.9.22 on a fan") has
each check and what is still untried.

    manifest.json    version, commit, and each file's name, size and SHA-256
    holofan.bin      the application image: the one to send over Wi-Fi

manifest.json is the file for a program to read: it names the OTA image
(files.ota.file) and gives its size and SHA-256 to check before sending.

## What's new in 0.9.22

Run on a fan: lists of 2, 8 and 9 clips played 72 changes over 3 to 4
laps each, every one confirmed by the fan's controller on the first try,
none late and none missed; a 30-entry list started and ran. The lists were
not filmed.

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
- Apart from list= and hwm=, nothing changes for a fan that is never
  sent a list.

Known limit: 0.9.22 keeps a catalog of at most 32 clip names. On a fan
with 33 clips on the card, #HLFD answered n=0 and #HLFS gave idx=0 while
the 33rd file played, so #HLFG<n> and #HLFD are no use with more than 32
clips. #HLFT, clip lists, #HLFN / #HLFR and loop all still play every clip
on the card. 0.9.27 (not yet run on a fan) drops the 32-name catalog.

The commands are #HLFH (start), #HLFF (stop) and #HLFI (ask):
docs/SERIAL_COMMANDS.md, "Clip lists".

This image also has 0.9.21's changes, run on a fan in 0.9.22:

- After a restart, the fan tells the WCB that last sent it a command that
  it restarted, and why ("[fan] restarted (rst=N)"). Seen twice, in one
  session before the lists, while the droid ran a test build of DroidNet
  Signal Booster: the fan's ESP restarted on a brownout (rst=9) 26 s and
  56 s after power-up, and the controller kept playing. Not seen again:
  every later boot was a power-up (rst=1), and no restart came during a
  list. A 5 s power cut gave one boot line and no restart report.
- It starts no maintenance join in its first 20 s after a boot. An earlier
  request waits, and the fan says so. On a fan: five Syncs asked for 5 s
  after power-up each waited, then finished on the first try.
- A maintenance session that #HLZX started goes back to the mesh by itself
  when nothing connects within 2 minutes, or nothing new connects for 10
  minutes. Start the update soon after the fan answers. A session started
  with power cycles or from the console waits for you. On a fan: the
  2-minute return, twice, and a 29-minute Sync that kept its session; the
  10-minute return is untried.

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
