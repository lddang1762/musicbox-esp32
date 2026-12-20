#pragma once

#include <vector>
#include <algorithm>
#include <SD.h>

#include "config.h"
#include "state.h"
#include "servo.h"


// ============================================================
// MIDI -> NOTE SERVOS
// ============================================================

// On song start the selected .mid is parsed from /MUSIC into a flat list of
// note on/off events timed in milliseconds, then replayed against the clock
// while the song is playing. Only notes that exist in NOTE_MIDI get a servo;
// everything else (and the drum channel) is skipped.
//
// Tempo: songs play at their written tempo unless the drive can't re-prime a
// tine in time for the closest same-note repeat; then the whole song is
// slowed just enough (planDrive() in servo.h, settings in config.h).

struct NoteEvent {
  uint32_t t;       // ticks while parsing, then milliseconds
  uint8_t  paper;   // 1..30
  uint8_t  on;      // 1 = press, 0 = release
};

struct TempoEvent {
  uint32_t tick;
  uint32_t us;      // microseconds per quarter note
};

static std::vector<NoteEvent> noteEvents;
static size_t   noteIdx       = 0;
static uint32_t noteLoadedSeq = 0;
static uint32_t noteElapsedMs = 0;
static uint32_t noteDuration  = 1;
static unsigned long noteLastTick = 0;
static bool     noteWasRunning = false;
static unsigned long noteGapUntil = 0;
static unsigned long noteLeadUntil = 0;

static bool     noteDown[NOTE_SERVO_COUNT + 1];
static uint32_t notePressedAt[NOTE_SERVO_COUNT + 1];
static uint32_t noteReleaseAt[NOTE_SERVO_COUNT + 1];   // 0 = none scheduled


// ---- servo actions -------------------------------------------------------

static void pressNote(int paper, uint32_t now) {
  // Rotate, then return home NOTE_PRESS_MS later regardless of note length.
  // A repeat while still down just restarts the timer.
  if (!noteDown[paper]) {
    int swing = NOTE_SERVO_PLAY_DEG_OVERRIDE[noteSlot(paper) - 1];
    if (swing == 0) swing = NOTE_SERVO_PLAY_DEG;
    setNoteServoAngle(paper, noteZeroDeg(paper) + noteServoTestDir(paper) * swing);
    noteDown[paper] = true;
  }
  notePressedAt[paper] = now;
  noteReleaseAt[paper] = now + NOTE_PRESS_MS;
  if (noteReleaseAt[paper] == 0) noteReleaseAt[paper] = 1;
}

static void releaseNote(int paper) {
  if (!noteDown[paper]) return;
  setNoteServoAngle(paper, noteZeroDeg(paper));
  noteDown[paper]      = false;
  noteReleaseAt[paper] = 0;
}

static void releaseAllNotes() {
  for (int p = 1; p <= NOTE_SERVO_COUNT; p++) releaseNote(p);
}


// ---- MIDI parsing --------------------------------------------------------

static bool rd8(File& f, uint8_t& b) {
  int c = f.read();
  if (c < 0) return false;
  b = (uint8_t)c;
  return true;
}

static bool rdVar(File& f, uint32_t& v) {
  v = 0;
  for (int i = 0; i < 4; i++) {
    uint8_t b;
    if (!rd8(f, b)) return false;
    v = (v << 7) | (b & 0x7F);
    if (!(b & 0x80)) return true;
  }
  return false;
}

static bool rdBE(File& f, int bytes, uint32_t& v) {
  v = 0;
  for (int i = 0; i < bytes; i++) {
    uint8_t b;
    if (!rd8(f, b)) return false;
    v = (v << 8) | b;
  }
  return true;
}

static int paperForMidi(uint8_t note) {
  for (int i = 0; i < NOTE_SERVO_COUNT; i++) {
    if (NOTE_MIDI[i] == note) return i + 1;
  }
  return 0;
}

static bool parseTrack(File& f, uint32_t end,
                       std::vector<TempoEvent>& tempos,
                       uint32_t& dropped, bool& truncated) {
  uint32_t tick    = 0;
  uint8_t  running = 0;

  while (f.position() < end) {
    uint32_t delta;
    if (!rdVar(f, delta)) return false;
    tick += delta;

    uint8_t st;
    if (!rd8(f, st)) return false;

    if (st < 0x80) {                       // running status: reuse last
      if (!running) return false;
      f.seek(f.position() - 1);
      st = running;
    } else if (st < 0xF0) {
      running = st;
    }

    if (st == 0xFF) {                      // meta
      running = 0;
      uint8_t  type;
      uint32_t len;
      if (!rd8(f, type) || !rdVar(f, len)) return false;

      if (type == 0x51 && len == 3) {
        uint32_t us;
        if (!rdBE(f, 3, us)) return false;
        if (us > 0) tempos.push_back({tick, us});
      } else {
        f.seek(f.position() + len);
      }
      if (type == 0x2F) break;
    } else if (st == 0xF0 || st == 0xF7) { // sysex
      running = 0;
      uint32_t len;
      if (!rdVar(f, len)) return false;
      f.seek(f.position() + len);
    } else {                               // channel message
      uint8_t type = st & 0xF0;
      uint8_t ch   = st & 0x0F;
      uint8_t d1, d2 = 0;
      if (!rd8(f, d1)) return false;
      if (type != 0xC0 && type != 0xD0) {
        if (!rd8(f, d2)) return false;
      }

      if (ch == 9) continue;               // drums

      bool on  = (type == 0x90 && d2 > 0);
      bool off = (type == 0x80) || (type == 0x90 && d2 == 0);
      if (!on && !off) continue;

      int paper = paperForMidi(d1);
      if (!paper) {
        if (on) dropped++;
        continue;
      }
      if (noteEvents.size() >= MAX_NOTE_EVENTS) {
        truncated = true;
        continue;
      }
      noteEvents.push_back({tick, (uint8_t)paper, (uint8_t)(on ? 1 : 0)});
    }
  }

  f.seek(end);
  return true;
}

// Returns true when noteEvents holds a playable song.
static bool loadMidiSong(const String& name) {
  noteEvents.clear();
  noteEvents.shrink_to_fit();

  if (!sdReady) return false;

  String path = name.startsWith("/") ? name : "/MUSIC/" + name;
  File f = SD.open(path);
  if (!f) {
    Serial.print("[MIDI] Cannot open ");
    Serial.println(path);
    return false;
  }

  uint8_t magic[4];
  uint32_t len, fmt, ntrk, div;
  bool ok = f.read(magic, 4) == 4 && memcmp(magic, "MThd", 4) == 0 &&
            rdBE(f, 4, len) && rdBE(f, 2, fmt) && rdBE(f, 2, ntrk) && rdBE(f, 2, div);
  if (!ok || len < 6 || div == 0 || (div & 0x8000)) {
    Serial.println("[MIDI] Bad or unsupported header (SMPTE timing not supported)");
    f.close();
    return false;
  }
  f.seek(8 + len);

  std::vector<TempoEvent> tempos;
  uint32_t dropped   = 0;
  bool     truncated = false;

  for (uint32_t t = 0; t < ntrk; t++) {
    uint8_t  id[4];
    uint32_t tlen;
    if (f.read(id, 4) != 4 || !rdBE(f, 4, tlen)) break;
    uint32_t end = f.position() + tlen;

    if (memcmp(id, "MTrk", 4) == 0) {
      if (!parseTrack(f, end, tempos, dropped, truncated)) {
        Serial.println("[MIDI] Track parse error — using what was read");
        f.seek(end);
      }
    } else {
      f.seek(end);
    }
  }
  f.close();

  if (noteEvents.empty()) {
    Serial.println("[MIDI] No playable notes");
    return false;
  }

  // Merge tracks: time order, releases before presses on the same tick.
  std::stable_sort(tempos.begin(), tempos.end(),
                   [](const TempoEvent& a, const TempoEvent& b) { return a.tick < b.tick; });
  std::stable_sort(noteEvents.begin(), noteEvents.end(),
                   [](const NoteEvent& a, const NoteEvent& b) {
                     return a.t != b.t ? a.t < b.t : a.on < b.on;
                   });

  // Ticks -> ms through the song's own tempo map.
  size_t   ti       = 0;
  uint64_t baseUs   = 0;
  uint32_t baseTick = 0;
  uint32_t curUs    = 500000;   // MIDI default 120 bpm

  for (auto& ev : noteEvents) {
    while (ti < tempos.size() && tempos[ti].tick <= ev.t) {
      baseUs  += (uint64_t)(tempos[ti].tick - baseTick) * curUs / div;
      baseTick = tempos[ti].tick;
      curUs    = tempos[ti].us;
      ti++;
    }
    ev.t = (uint32_t)((baseUs + (uint64_t)(ev.t - baseTick) * curUs / div) / 1000);
  }

  // Closest repeat of the same tine, at the written tempo.
  static uint32_t lastOn[NOTE_SERVO_COUNT + 1];
  static bool     seenOn[NOTE_SERVO_COUNT + 1];
  memset(seenOn, 0, sizeof(seenOn));
  uint32_t minGap   = 0;   // 0 = no repeats
  uint32_t minGapAt = 0;

  for (const auto& ev : noteEvents) {
    if (!ev.on) continue;
    if (seenOn[ev.paper]) {
      uint32_t gap = ev.t - lastOn[ev.paper];
      if (gap >= DRIVE_MIN_REPEAT_MS && (minGap == 0 || gap < minGap)) {
        minGap   = gap;
        minGapAt = lastOn[ev.paper];
      }
    }
    seenOn[ev.paper] = true;
    lastOn[ev.paper] = ev.t;
  }

  // Drive speed for this song, and how much to slow it if even the fastest
  // speed can't re-prime a tine in time (see config.h).
  DrivePlan plan = planDrive(minGap);
  if (plan.slowNum != plan.slowDen) {
    for (auto& ev : noteEvents) {
      ev.t = (uint32_t)((uint64_t)ev.t * plan.slowNum / plan.slowDen);
    }
  }
#if DRIVE_AUTO_SPEED
  requestServoSpeed(plan.speed);   // updateServo() applies it, live if already spinning
#endif

  noteDuration = noteEvents.back().t + NOTE_END_TAIL_MS;

  float    playRate = (float)plan.slowDen / (float)plan.slowNum;   // 1.0 = as written
  uint32_t firstUs  = tempos.empty() ? 500000 : tempos[0].us;
  Serial.print("[MIDI] ");
  Serial.print(name);
  Serial.print(": ");
  Serial.print(noteEvents.size());
  Serial.print(" events, ");
  Serial.print(dropped);
  Serial.print(" out-of-range notes skipped, ");
  Serial.print(noteDuration / 1000.0f, 1);
  Serial.print("s, first tempo ");
  Serial.print(60000000.0f / firstUs, 1);
  Serial.println(" bpm");
  if (truncated) Serial.println("[MIDI] WARNING: event limit hit, song truncated");

  Serial.print("[MIDI] Closest same-note repeat: ");
  if (minGap) {
    Serial.print(minGap);
    Serial.print(" ms at ");
    Serial.print(minGapAt / 1000.0f, 2);
    Serial.print("s");
  } else {
    Serial.print("none");
  }
  Serial.print(" -> drive offset ");
  Serial.print(plan.offset);
  Serial.print(" (pulse ");
  Serial.print(plan.speed);
  Serial.println(DRIVE_AUTO_SPEED ? ")" : ", auto speed off)");
  if (playRate < 1.0f) {
    Serial.print("[MIDI] Too fast for the drive: playing at ");
    Serial.print(playRate * 100.0f, 1);
    Serial.print("% speed (");
    Serial.print(60000000.0f / firstUs * playRate, 1);
    Serial.println(" bpm)");
  }

  return true;
}


// ---- main loop hook ------------------------------------------------------

void updateNotePlayer(unsigned long now) {
  if (!servoReady) return;

  // New song (or the same one restarted): reload and rewind.
  if (songStartSeq != noteLoadedSeq) {
    noteLoadedSeq = songStartSeq;
    releaseAllNotes();

    noteSongLoaded = (hasSong && songIndex >= 0) && loadMidiSong(filename);
    noteIdx        = 0;
    noteElapsedMs  = 0;
    noteLastTick   = now;
    noteWasRunning = false;
    noteGap        = false;
    noteDriveOff   = false;
  }

  bool run = noteSongLoaded && musicBoxPower && isPlaying && hasSong;

  if (!run) {
    if (noteWasRunning) {
      releaseAllNotes();
      noteWasRunning = false;
    }
    noteLastTick = now;
    return;
  }

  // Entering play (new song or resume): the drive motor must have been
  // running DRIVE_LEAD_MS before any note servo moves. If it is already
  // running (e.g. started during the gap) only the remainder is waited.
  if (!noteWasRunning) {
    noteLeadUntil = (servoRunning ? servoRunSince : now) + DRIVE_LEAD_MS;
  }
  noteWasRunning = true;

  // Between songs: servos home, bar full, then hand off to the next song.
  if (noteGap) {
    // Restart the drive motor DRIVE_LEAD_MS before the gap ends.
    if (noteDriveOff && (long)(now - (noteGapUntil - DRIVE_LEAD_MS)) >= 0) {
      noteDriveOff = false;
    }

    if ((long)(now - noteGapUntil) >= 0) {
      noteGap       = false;
      noteIdx       = 0;
      noteElapsedMs = 0;
      noteLastTick  = now;
      progress      = 0.0f;
      songEnded     = true;   // next queued song, or this one repeats
    }
    return;
  }

  // Lead-in: drive motor running, song clock and notes held back.
  if ((long)(now - noteLeadUntil) < 0) {
    noteLastTick = now;
    return;
  }

  noteElapsedMs += (uint32_t)(now - noteLastTick);
  noteLastTick   = now;

  uint32_t nowMs = (uint32_t)now;

  while (noteIdx < noteEvents.size() && noteEvents[noteIdx].t <= noteElapsedMs) {
    const NoteEvent& ev = noteEvents[noteIdx++];
    if (ev.on) pressNote(ev.paper, nowMs);   // note-offs are ignored
  }

  for (int p = 1; p <= NOTE_SERVO_COUNT; p++) {
    if (noteDown[p] && noteReleaseAt[p] && (int32_t)(nowMs - noteReleaseAt[p]) >= 0) {
      releaseNote(p);
    }
  }

  progress = (float)noteElapsedMs / (float)noteDuration;
  if (progress > 1.0f) progress = 1.0f;

  if (noteElapsedMs >= noteDuration) {
    zeroAllNoteServos();
    for (int p = 1; p <= NOTE_SERVO_COUNT; p++) { noteDown[p] = false; noteReleaseAt[p] = 0; }
    progress     = 1.0f;
    noteGap      = true;
    noteDriveOff = true;     // stop the handle; it restarts before the next song
    noteGapUntil = now + SONG_GAP_MS;
  }
}
