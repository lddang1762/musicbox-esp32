# Music box MIDI tools

Command-line helpers for preparing songs for the music box. They need only
Python 3 (standard library, no `pip install`). Run them from the sketch folder:

```sh
cd ~/Documents/Arduino/esp32-test
tools/<tool> --help
```

`transpose-midi` and `speed-midi` read the note table (`NOTE_MIDI`) and drive
settings (`DRIVE_*`, `SERVO_*`) from `config.h`, so their reports match what
the firmware will do. Use `--config path/to/config.h` to point at a different
copy. `midilib.py` is shared code used by the tools, not a command.

Typical workflow:

1. `band-to-midi` if the song is a GarageBand project.
2. `transpose-midi` to fit it onto the 30-note comb and see problem notes.
3. Fix problems in your DAW (or use `--fold`), then re-run step 2.
4. `speed-midi` if you want it faster or slower.

---

## transpose-midi

Shifts a song to the key where the most notes land on the comb, reports
what won't play, and writes `<name>.transposed.mid`.

```sh
tools/transpose-midi song.mid                # pick the best shift, write song.transposed.mid
tools/transpose-midi *.mid                   # several files at once
tools/transpose-midi song.mid --dry-run      # report only, write nothing
tools/transpose-midi song.mid --shift -12    # force a shift in semitones
tools/transpose-midi song.mid --fold         # move off-comb notes up/down an octave when that fits
```

The report shows:

- **Shift chosen** and how many notes are playable. Ties go to the smallest
  shift, then upward.
- **Unplayable notes**, grouped by pitch, with each occurrence's bar, beat and
  time, and whether an octave up or down would fit. Without `--fold` these
  notes are dropped from the output.
- **Quick repeats**: the same note played again faster than an eighth note,
  measured from the start of one note to the start of the next. When the
  first note ends doesn't matter.
  The tine may not re-prime in time. Two hits at the same moment are labelled
  "doubled".
- **On the box**: the closest same-note repeat, the drive speed the firmware
  will pick, and whether the box has to slow the whole song down to keep up.

Drum-channel notes (channel 10) are ignored. Files already named
`.transposed.mid` are skipped.

---

## speed-midi

Makes a song faster or slower by scaling its tempo. The BPM changes
proportionally, so the file still plays correctly in a DAW.

```sh
tools/speed-midi +25 song.mid                # 25% faster → song.25pct-faster.mid
tools/speed-midi -25 song.mid                # 25% slower → song.25pct-slower.mid
tools/speed-midi 10% a.mid b.mid             # several files
tools/speed-midi -20 song.mid -o Slow.mid    # choose the output name (one file only)
tools/speed-midi +25 song.mid --dry-run      # summary only
```

`percent` can be from -90 to +400 and can't be 0. A trailing `%` is allowed.
The tool won't overwrite the input file.

The summary shows the old and new tempo, the song length, and the box plan
for the new speed. The last line is the **net change on the box**. If the
song is already too fast for the drive, speeding it up may change nothing on
the box, because the firmware will slow it back down.

---

## band-to-midi

Extracts the notes from a GarageBand `.band` project into a `.mid` file.
Use it when GarageBand won't export MIDI.

```sh
tools/band-to-midi ~/Downloads/midi/luma.band               # writes luma.mid next to it
tools/band-to-midi ~/Downloads/midi/luma.band -o Luma.mid
```

The output has one track per GarageBand track, plus the tempo, time
signature and track names, at 960 PPQ.

Limitations:

- GarageBand's file format is undocumented and this tool is reverse-engineered.
  Check the result, for example by running `transpose-midi --dry-run` on it.
- Only notes, tempo, time signature and track names are extracted. Controllers,
  sustain pedal and automation are not.
- Region looping and trimming are not applied. Notes come out as stored in
  each region, so a looped region plays only once.
- Save the project in GarageBand first. The tool reads the last saved version.
