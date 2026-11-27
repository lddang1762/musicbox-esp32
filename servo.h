#pragma once

#include <Wire.h>
#include <Adafruit_PWMServoDriver.h>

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
  for (int p = 1; p <= NOTE_SERVO_COUNT; p++) setNoteServoAngle(p, NOTE_SERVO_ZERO_DEG);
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


// ============================================================
// SETUP
// ============================================================

void setupServo() {
  Serial.println();
  Serial.println("[SERVO] Initializing...");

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
  zeroAllNoteServos();   // board 1 note servos (board 2 is zeroed below)

  // Second board for note servos. Optional: the driving servo still works
  // if it is missing.
  Wire.beginTransmission(PCA9685_ADDRESS_2);
  if (Wire.endTransmission() == 0) {
    pwm2.begin();
    pwm2.setOscillatorFrequency(PCA9685_OSC_FREQ);
    pwm2.setPWMFreq(SERVO_FREQ);
    delay(10);
    servo2Ready = true;
    Serial.println("[SERVO] Second PCA9685 (0x41) ready");
    zeroAllNoteServos();   // park everything at zero on boot too
  } else {
    Serial.println("[SERVO] Second PCA9685 (0x41) not found");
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
