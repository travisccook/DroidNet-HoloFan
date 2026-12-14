# HoloFan firmware release

Version 0.9.22, built from commit 16c257c with firmware/holofan/build.sh (ESP-IDF 11edebdbbe, release/v5.4).
Not yet run on a fan: it has passed the native tests and builds, nothing
more. The last image that ran on a fan is 0.9.20 (commit 3c7af72).

    manifest.json    version, commit, and each file's name, size and SHA-256
    holofan.bin      the application image: the one to send over Wi-Fi

manifest.json is the file for a program to read: it names the OTA image
(files.ota.file) and gives its size and SHA-256 to check before sending.

## What's new in 0.9.22

Not yet run on a fan.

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

This image also has 0.9.21's changes, not yet run on a fan either:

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
