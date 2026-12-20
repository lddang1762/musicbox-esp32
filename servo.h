#pragma once

#include <Wire.h>
#include <Adafruit_PWMServoDriver.h>
#include <Preferences.h>

#include "config.h"
#include "state.h"


// ============================================================
// PCA9685
// ============================================================

// Continuous-rotation SG90 driven from a PCA9685 on the same I2C bus
// as the OLED (SDA 21 / SCL 22). Wire.begin() is called once in the
// sketch's setup() before setupServo() runs, so it is not repeated here.

Adafruit_PWMServoDriver pwm = Adafruit_PWMServoDriver(PCA9685_ADDRESS);

Adafruit_PWMServoDriver pwm2 = Adafruit_PWMServoDriver(PCA9685_ADDRESS_2);

bool servoReady   = false;
bool servo2Ready  = false;
bool servoRunning = false;
unsigned long servoRunSince = 0;   // millis() when the drive motor last started


// ============================================================
// NOTE SERVO HELPERS
// ============================================================

// Servos were wired in reverse: paper 1 (lowest note) is the LAST physical
// slot (0x42 ch15) and paper 30 (highest) is the first (0x40 ch1).
// Physical slot 1..30 runs 0x40 ch1-15 then 0x42 ch1-15.
static inline int noteSlot(int paper) {
  return NOTE_SERVO_COUNT + 1 - paper;
}

// ============================================================
// PER-SERVO ZERO POSITIONS (persisted in NVS)
// ============================================================

// Zero angle in degrees, indexed by PHYSICAL slot (index 0 = 0x40 ch1), the
// same indexing as NOTE_SERVO_INVERT. Defaults to NOTE_SERVO_ZERO_DEG until
// saved from the dev page; the saved values survive power cycles.
static uint8_t noteServoZero[NOTE_SERVO_COUNT];

// Staged by the HTTP handler (core 0); applied + saved by updateServoZeros()
// in the main loop so flash and I2C writes stay on core 1.
static uint8_t       pendingServoZero[NOTE_SERVO_COUNT];
static volatile bool servoZeroDirty = false;

static const char* SERVO_ZERO_NS  = "musicbox";
static const char* SERVO_ZERO_KEY = "servoZero";

// Zero angle for paper position 1..30.
static inline int noteZeroDeg(int paper) {
  return noteServoZero[NOTE_SERVO_COUNT - paper];   // slot - 1 == 30 - paper
}

static void loadServoZeros() {
  for (int i = 0; i < NOTE_SERVO_COUNT; i++) noteServoZero[i] = NOTE_SERVO_ZERO_DEG;

  Preferences prefs;
  prefs.begin(SERVO_ZERO_NS, true);
  uint8_t saved[NOTE_SERVO_COUNT];
  bool ok = prefs.getBytesLength(SERVO_ZERO_KEY) == NOTE_SERVO_COUNT &&
            prefs.getBytes(SERVO_ZERO_KEY, saved, NOTE_SERVO_COUNT) == NOTE_SERVO_COUNT;
  prefs.end();

  if (!ok) return;
  for (int i = 0; i < NOTE_SERVO_COUNT; i++) {
    if (saved[i] <= 180) noteServoZero[i] = saved[i];
  }
  Serial.println("[SERVO] Loaded saved zero positions");
}

static void saveServoZeros() {
  Preferences prefs;
  prefs.begin(SERVO_ZERO_NS, false);
  prefs.putBytes(SERVO_ZERO_KEY, noteServoZero, NOTE_SERVO_COUNT);
  prefs.end();
}

// Called from the async TCP task. Values must already be validated (0..180).
void requestServoZeros(const uint8_t* zeros) {
  memcpy(pendingServoZero, zeros, NOTE_SERVO_COUNT);
  servoZeroDirty = true;
}


// Paper 1..30 -> board/channel.
static void setNoteServoAngle(int paper, int deg) {
  if (paper < 1 || paper > NOTE_SERVO_COUNT) return;
  if (deg < 0)   deg = 0;
  if (deg > 180) deg = 180;

  int  slot    = noteSlot(paper);
  bool second  = slot > NOTE_SERVOS_PER_BOARD;
  int  channel = second ? slot - NOTE_SERVOS_PER_BOARD : slot;
  if (second && !servo2Ready) return;

  float us    = NOTE_SERVO_MIN_US + (NOTE_SERVO_MAX_US - NOTE_SERVO_MIN_US) * (deg / 180.0f);
  int   count = (int)(us / (1000000.0f / SERVO_FREQ / 4096.0f) + 0.5f);

  (second ? pwm2 : pwm).setPWM(channel, 0, count);
}

static void zeroAllNoteServos() {
  for (int p = 1; p <= NOTE_SERVO_COUNT; p++) setNoteServoAngle(p, noteZeroDeg(p));
}

// +1 = clockwise, -1 = counter-clockwise, per the bench-test plan.
// Direction was calibrated by physical slot, so it is keyed by slot, not paper.
static int noteServoTestDir(int paper) {
  int  slot = noteSlot(paper);
  bool ccw  = (slot >= 11 && slot <= 20);
  int  sign = ccw ? -1 : 1;
  if (!NOTE_SERVO_CW_POSITIVE) sign = -sign;
  if (NOTE_SERVO_INVERT[slot - 1]) sign = -sign;
  return sign;
}


// Live pulse used while spinning. Seeded from the calibrated SERVO_SPEED and
// retunable at runtime via GET /api/servo?speed=N for bench testing; not
// persisted, so a reboot returns to the config.h value.
volatile int  servoSpeed      = SERVO_SPEED;
volatile bool servoSpeedDirty = false;


// Pulse width in microseconds for a given count, for reporting.
static float servoPulseUs(int counts) {
  return counts * (1000000.0f / SERVO_FREQ / 4096.0f);
}


// Called from the async TCP task (core 0). Only stores the value — a 32-bit
// aligned store is atomic, so the main loop reads it safely — and flags it
// for updateServo() to push to the PCA9685 on core 1. Every I2C write stays
// on one core this way, the same reason power transitions are applied from
// the loop rather than inside the request handler.
void requestServoSpeed(int speed) {
  servoSpeed      = speed;
  servoSpeedDirty = true;
}


// ---- Drive speed model (see "Per-song drive speed and tempo" in config.h) ----
// Speed is linear in (|offset| - DRIVE_DEADBAND), anchored at
// DRIVE_DEG_PER_SEC measured at SERVO_OFFSET. Offsets here are magnitudes.

static float driveDegPerSec(int mag) {
  return DRIVE_DEG_PER_SEC * (float)(mag - DRIVE_DEADBAND) /
         (float)(abs(SERVO_OFFSET) - DRIVE_DEADBAND);
}

// Time for one priming half turn at this offset.
static uint32_t driveHalfTurnMs(int mag) {
  return (uint32_t)ceilf(DRIVE_PRIME_DEG * 1000.0f / driveDegPerSec(mag));
}

// Smallest offset that finishes a half turn within ms (rounded up, so it is
// never slower than needed).
static int driveMagForMs(float ms) {
  float needDegPerSec = DRIVE_PRIME_DEG * 1000.0f / ms;
  return (int)ceilf(DRIVE_DEADBAND +
                    (abs(SERVO_OFFSET) - DRIVE_DEADBAND) * needDegPerSec / DRIVE_DEG_PER_SEC);
}

struct DrivePlan {
  int      speed;     // PCA9685 pulse count, same convention as SERVO_SPEED
  int      offset;    // signed, same convention as SERVO_OFFSET
  uint32_t slowNum;   // song time is multiplied by slowNum / slowDen (>= 1)
  uint32_t slowDen;
};

// Plans a song whose closest same-note repeat is gapMs apart (0 = none).
static DrivePlan planDrive(uint32_t gapMs) {
#if DRIVE_AUTO_SPEED
  const int slowest = abs(DRIVE_OFFSET_SLOWEST);
  const int fastest = abs(DRIVE_OFFSET_FASTEST);
#else
  const int slowest = abs(SERVO_OFFSET);
  const int fastest = abs(SERVO_OFFSET);
#endif

  DrivePlan plan = {0, 0, 1, 1};
  int mag = slowest;

  if (gapMs > 0) {
    uint32_t needMs = driveHalfTurnMs(fastest) + DRIVE_HEADROOM_MS;
    if (gapMs < needMs) {
      // Too fast even at full drive speed: stretch the song so the closest
      // repeat becomes exactly needMs.
      mag          = fastest;
      plan.slowNum = needMs;
      plan.slowDen = gapMs;
    } else {
      mag = driveMagForMs((float)(gapMs - DRIVE_HEADROOM_MS));
      if (mag < slowest) mag = slowest;
      if (mag > fastest) mag = fastest;
    }
  }

  plan.offset = (SERVO_OFFSET < 0 ? -1 : 1) * mag;
  plan.speed  = SERVO_STOP - plan.offset;
  return plan;
}


// ============================================================
// SETUP
// ============================================================

void setupServo() {
  Serial.println();
  Serial.println("[SERVO] Initializing...");
  loadServoZeros();

  // The Adafruit driver's begin() returns nothing, so probe the address
  // first — a missing PCA9685 would otherwise fail silently and every
  // later setPWM() would block on a bus that never ACKs.
  Wire.beginTransmission(PCA9685_ADDRESS);
  if (Wire.endTransmission() != 0) {
    servoReady = false;
    Serial.println("[SERVO] PCA9685 not found — servo disabled");
    return;
  }

  pwm.begin();
  pwm.setOscillatorFrequency(PCA9685_OSC_FREQ);
  pwm.setPWMFreq(SERVO_FREQ);
  delay(10);

  // Start stopped.
  pwm.setPWM(SERVO_CHANNEL, 0, SERVO_STOP);
  servoRunning = false;
  servoReady   = true;

  Serial.println("[SERVO] Initialized (stopped)");

  // Second board for note servos. Optional: the driving servo still works
  // if it is missing.
  Wire.beginTransmission(PCA9685_ADDRESS_2);
  if (Wire.endTransmission() == 0) {
    pwm2.begin();
    pwm2.setOscillatorFrequency(PCA9685_OSC_FREQ);
    pwm2.setPWMFreq(SERVO_FREQ);
    delay(10);
    servo2Ready = true;
    Serial.println("[SERVO] Second PCA9685 (0x42) ready");
  } else {
    Serial.println("[SERVO] Second PCA9685 (0x42) not found");
  }

  // Park every note servo at zero one at a time. Moving all 30 at once is a
  // large current surge that browns out a shared 5V rail at boot.
  for (int p = 1; p <= NOTE_SERVO_COUNT; p++) {
    setNoteServoAngle(p, noteZeroDeg(p));
    delay(BOOT_SERVO_STAGGER_MS);
  }
}


// ============================================================
// POLL (called from loop)
// ============================================================

// Mirrors isPlaying onto the servo: spinning while a song plays, stopped
// otherwise. Writes only on a state change so the I2C bus isn't hit every
// loop tick — the PCA9685 latches its output until the next write.

void updateServo(unsigned long now) {
  if (!servoReady) return;

  // New zero positions from the dev page: save, then move only the servos
  // that changed (one at a time, like boot) unless a song is in progress —
  // those pick up the new zero the next time they park.
  if (servoZeroDirty) {
    servoZeroDirty = false;

    uint8_t next[NOTE_SERVO_COUNT];
    memcpy(next, pendingServoZero, NOTE_SERVO_COUNT);

    bool idle = !servoRunning;
    for (int slot = 1; slot <= NOTE_SERVO_COUNT; slot++) {
      if (next[slot - 1] == noteServoZero[slot - 1]) continue;
      noteServoZero[slot - 1] = next[slot - 1];
      if (idle) {
        setNoteServoAngle(NOTE_SERVO_COUNT + 1 - slot, next[slot - 1]);
        delay(BOOT_SERVO_STAGGER_MS);
      }
    }

    saveServoZeros();
    Serial.println("[SERVO] Zero positions saved");
  }

  // Apply a speed change requested over HTTP. Re-pulse only while spinning;
  // otherwise the new value takes effect the next time a song starts.
  if (servoSpeedDirty) {
    servoSpeedDirty = false;

    if (servoRunning) {
      pwm.setPWM(SERVO_CHANNEL, 0, servoSpeed);
    }

    Serial.print("[SERVO] Speed set to ");
    Serial.print(servoSpeed);
    Serial.print(" (");
    Serial.print(servoPulseUs(servoSpeed), 1);
    Serial.print(" us)");
    Serial.println(servoRunning ? " — applied" : " — pending next play");
  }

  bool shouldRun = musicBoxPower && isPlaying && !noteDriveOff;

  if (shouldRun == servoRunning) return;

  servoRunning = shouldRun;
  if (shouldRun) servoRunSince = now;
  pwm.setPWM(SERVO_CHANNEL, 0, shouldRun ? servoSpeed : SERVO_STOP);

  Serial.print("[SERVO] ");
  Serial.println(shouldRun ? "Running" : "Stopped");

  // Pause / stop / power-off: park every note servo at zero. (The note
  // player in midi_player.h drives them while playing.)
  if (!shouldRun) zeroAllNoteServos();
}
