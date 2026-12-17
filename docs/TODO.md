# To do

Open problems, with what is known. Every fact here was measured or seen on a
fan unless it says otherwise.

## The picture skips while the fan plays sound

**Seen (2026-12-14, 0.9.22, fan raised in the dome):** while a clip's sound
plays, the hologram has artifacts, as if it skips; they stop when the sound
stops. The owner found volume 1 better than 3: there a full-color clip was
"clean enough to be acceptable".

**Known:**

- The supply dips with the volume (docs/HOW_IT_WORKS.md, section 7): under
  3.10 V for 32-33 % of the time at volume 3, 8 % at 2, 4 % at 1.
- It is not the amount of data: every frame carries 1,600 bytes of sound, so
  a silent clip streams exactly as much.
- The ESP had two brownout restarts (rst=9) the same morning, 26 s and 56 s
  after power-up.

**For now (0.9.24):** the fan starts at volume 1 and warns above it.

**Not known:** whether the dips themselves cause the skips (the MCU or the
LED drivers losing a line), or the sound path makes the MCU late with the
picture. Both would grow with sound; only the first should grow with volume.

**To try:**

- [ ] Film the same clip at volumes 1, 2 and 3, and a silent copy, and count
      the skips. Is volume 1 really clean, or only better?
- [ ] A copy of the clip with the sound 6 and 12 dB quieter, at volume 3. The
      hum DroidNet adds is loud (rms 0.29, peak 0.87 of full scale). If the
      skips go, a quieter hum gives a clean picture at any volume.
- [ ] Brightness 1 against 2 at volume 3: the LEDs draw from the same supply.
- [ ] The 5 V feed at the fan under load: the supply, the cable, the
      connectors and the lift's relay. Measure while a loud clip plays, then
      try a short, thick cable straight from a strong 5 V supply.
- [ ] A large capacitor across the fan's 5 V input, if the feed is what dips.
- [ ] Run `#HLFE3730` after each change and compare with the numbers above.
- [ ] 0.9.30 rides out brownouts instead of restarting (built, host-tested,
      not on a fan): the checks in firmware/holofan/README.md, "0.9.30". It
      keeps uploads and plays going through a dip; it does not touch the
      skips, which the MCU and LEDs see in the same dips.

**Done when** the picture is clean at volume 3; then the start volume and the
warning can go.
