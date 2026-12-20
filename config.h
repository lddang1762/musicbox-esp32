#pragma once

// ============================================================
// WIFI
// ============================================================

// Credentials are NOT stored in the firmware. On first boot the box waits for
// them over Bluetooth (see provisionWiFiOverBle in wifi_manager.h) and the
// WiFi stack then keeps them in flash across power cycles.
const char* HOSTNAME = "musicbox";

// First-boot Bluetooth setup, used with Espressif's "ESP BLE Provisioning" app.
// The BLE name is BLE_NAME_PREFIX + 4 hex digits of the chip's MAC.
const char* BLE_NAME_PREFIX = "MUSICBOX_";

// Dev only: enables POST /api/wifi/clear, which forgets the saved WiFi
// credentials and reboots into Bluetooth setup. Set to 0 for a shipping build —
// the route is unauthenticated.
#define ENABLE_WIFI_CLEAR_ROUTE 1

// Dev only: enables GET/POST /api/servo-zero, which reads and rewrites the
// saved per-servo zero positions. Unauthenticated; set to 0 for a shipping build.
#define ENABLE_SERVO_ZERO_ROUTE 1


// ============================================================
// OLED — 2.42" SSD1309, I2C on SDA 21 / SCL 22
// ============================================================

// The SSD1309 is command-compatible with the SSD1306, so Adafruit_SSD1306
// drives it directly; only the panel size changes (128x32 -> 128x64).
//
// OLED_RESET: leave at -1 only if the module's RES pin is tied high on the
// board. Unlike the SSD1306 the SSD1309 has no reliable power-on reset, so
// if your module breaks RES out to a header pin, wire it to a free GPIO and
// set it here (e.g. 17) — otherwise the panel may come up blank.

#define SCREEN_WIDTH  128
#define SCREEN_HEIGHT 64
#define OLED_RESET    -1
#define OLED_ADDRESS  0x3C


// ============================================================
// OLED LAYOUT
// ============================================================

// Status bar across the top (Wi-Fi indicator), then a divider, then the
// content region used by song-select and now-playing.

#define WIFI_ICON_Y    1    // 7 px tall, rows 1..7
#define DIVIDER_Y      10
#define CONTENT_TOP    12

#define SELECT_ROW_H   8
#define SELECT_ROWS    ((SCREEN_HEIGHT - CONTENT_TOP) / SELECT_ROW_H)  // 6

#define NP_TITLE_Y     16   // filename, text size 2
#define NP_STATUS_Y    38   // "Playing..." / "Paused", text size 1
#define NP_BAR_Y       50
#define NP_BAR_H       10


// ============================================================
// POWER PIN
// ============================================================

// Set to the GPIO controlling music-box power.
// Leave at -1 if power is controlled externally.

#define POWER_PIN -1


// ============================================================
// SD CARD
// ============================================================

#define SD_CS 5

#define SD_INIT_RETRIES        5
#define SD_INIT_RETRY_DELAY_MS 500


// ============================================================
// BUTTONS
// ============================================================

// Power keeps its own push button. Prev / Play-Pause / Next / Stop are all
// handled by the rotary encoder below.

#define BTN_POWER      32

#define BTN_DEBOUNCE_MS 50


// ============================================================
// ROTARY ENCODER (replaces Prev / Play-Pause / Next / Stop)
// ============================================================

// Wired to the GPIOs the old Prev / Play-Pause / Next buttons used, so those
// wires can simply move to the encoder. GPIO 33 (old Stop) is now free.
// (Pins match the actual wiring: switch on GPIO 25, rotation pins on 27 / 26.)
//
//   Song select : each click = Prev (left) / Next (right) cursor move
//   Playback    : turn >= ENC_PLAYBACK_DEGREES = previous / next song
//   Short press : play / pause (or play the highlighted song)
//   Hold        : ENC_HOLD_STOP_MS = stop

#define ENC_A   27    // outer rotation pin (CLK)
#define ENC_B   26    // outer rotation pin (DT)
#define ENC_SW  25    // push switch, active LOW (INPUT_PULLUP)

// Quadrature transitions per click. 4 for most KY-040 / EC11 encoders;
// use 2 if one click only registers as half a step.
#define ENC_COUNTS_PER_DETENT 4

// Clicks per full revolution (printed on the datasheet; 20 is typical for
// KY-040 / EC11). Playback needs ceil(ENC_PLAYBACK_DEGREES / (360 / this)).
#define ENC_DETENTS_PER_REV   20
#define ENC_PLAYBACK_DEGREES  90
#define ENC_PLAYBACK_DETENTS  ((ENC_PLAYBACK_DEGREES * ENC_DETENTS_PER_REV + 359) / 360)

// Turning that pauses this long starts over, so slow drift during playback
// doesn't add up to an accidental skip.
#define ENC_TURN_TIMEOUT_MS   500

#define ENC_HOLD_STOP_MS      1000

// Swap if turning right moves left.
#define ENC_REVERSE           true    // clockwise = Next with this wiring


// ============================================================
// SERVO (PCA9685 -> continuous-rotation SG90)
// ============================================================

// Shares the OLED's I2C bus (SDA 21 / SCL 22).

#define PCA9685_ADDRESS  0x40
#define PCA9685_OSC_FREQ 27000000

#define SERVO_CHANNEL 0
#define SERVO_FREQ    50

// Calibrated in servo_test.ino:
//   SERVO_STOP   = pulse where the continuous servo sits still
//   SERVO_OFFSET = distance from SERVO_STOP, which sets speed and torque
//
// A continuous-rotation servo takes its direction from which side of
// SERVO_STOP the pulse falls on, and its speed from how far away it is.
// Mirroring the offset about SERVO_STOP therefore reverses direction at
// identical speed and torque — flip the sign in SERVO_SPEED to swap it.

#define SERVO_STOP   290
#define SERVO_OFFSET -50

#define SERVO_SPEED  (SERVO_STOP - SERVO_OFFSET)   // below stop = reverse

// Bounds accepted by GET /api/servo?speed=N. One count is ~4.88 us at 50 Hz,
// so this spans roughly the standard 1000-2000 us servo pulse window.

#define SERVO_PULSE_MIN 205
#define SERVO_PULSE_MAX 410

// ---- Per-song drive speed and tempo ----
// Every half turn (180 deg) of the drive re-primes the next tine, which also
// mutes whatever that tine last played. When a song loads, the player finds
// its two closest hits on the same note (in real time, through the song's
// own tempo map) and:
//   - picks the SLOWEST drive speed that finishes a half turn at least
//     DRIVE_HEADROOM_MS before that repeat, so notes ring as long as possible;
//   - if even DRIVE_OFFSET_FASTEST can't make it, plays the whole song
//     slower, just enough that the fastest speed has its headroom.
// Songs never play faster than written. Songs that never repeat a note play
// at their own tempo with the drive at its slowest.
//
// Applied when a song loads; it replaces SERVO_OFFSET and any
// /api/servo?speed=N override for that song. Set to 0 to always drive at
// SERVO_OFFSET (songs are still slowed if that speed can't keep up).
#define DRIVE_AUTO_SPEED      1

// Offset range, in the same units and sign as SERVO_OFFSET. Past about 55 to 60
// counts (~270-290 us from stop) an SG90 360 is at full speed, so going
// further gains nothing. Under about 30 its torque and speed become inconsistent
// under load.
#define DRIVE_OFFSET_SLOWEST  -30
#define DRIVE_OFFSET_FASTEST  -60

// Speed model: degrees per second the drive turns AT SERVO_OFFSET, with the
// mechanism attached. MEASURE THIS: time 10 full turns at the default speed,
// then set this to 3600 / seconds. Speed is treated as linear in
// (|offset| - DRIVE_DEADBAND), which is close enough for an SG90 360 in this range.
#define DRIVE_DEG_PER_SEC     400.0f
#define DRIVE_DEADBAND        8       // offset counts where the servo barely turns

#define DRIVE_PRIME_DEG       180.0f  // rotation that re-primes a tine
#define DRIVE_HEADROOM_MS     50      // half turn must finish this long before the repeat
// Same-note hits closer than this are one strike doubled across tracks (the
// player just restarts that tine's timer), not a real repeat.
#define DRIVE_MIN_REPEAT_MS   30


// ============================================================
// NOTE SERVOS (30 positional servos on two PCA9685 boards)
// ============================================================

// Driving servo: 0x40 channel 0 (SERVO_CHANNEL above).
// Servos are wired in reverse note order: highest note (paper 30) -> 0x40 ch1,
// lowest note (paper 1) -> 0x42 ch15. Physical slot s = 31 - paper;
// slots 1-15 -> 0x40 ch1-15, slots 16-30 -> 0x42 ch1-15.
// Channel 0 of 0x42 is unused.

#define PCA9685_ADDRESS_2  0x42   // A1 pads bridged (A0 would be 0x41)
#define NOTE_SERVO_COUNT   30
#define NOTE_SERVOS_PER_BOARD 15

// Note per paper position (index 0 = paper 1), for use when playing songs.
const uint8_t NOTE_MIDI[NOTE_SERVO_COUNT] = {
  53, 55, 60, 62, 64, 65, 67, 69, 70, 71,
  72, 73, 74, 75, 76, 77, 78, 79, 80, 81,
  82, 83, 84, 85, 86, 87, 88, 89, 91, 93
};

// Bench-test pulse mapping: 0..180 degrees = SERVO_ANGLE_MIN_US..MAX_US.
// "Zero" is placed at mid-travel (ZERO_DEG) so there is room to swing 30
// degrees either way. Set NOTE_SERVO_ZERO_DEG to 0 for the end-stop instead
// (then counter-clockwise moves would clamp at 0).
#define NOTE_SERVO_MIN_US     500
#define NOTE_SERVO_MAX_US     2500
#define NOTE_SERVO_ZERO_DEG   90
#define NOTE_SERVO_TEST_DEG   30
#define NOTE_SERVO_TEST_MS    1000

// Playback
#define NOTE_SERVO_PLAY_DEG   70      // swing from zero while a note sounds
#define NOTE_PRESS_MS         100     // time at the rotated position before returning home
// Drive motor runs this long before any note servo moves, to reset the plucks.
// During the gap between songs it starts this far before the gap ends.
// Delay between servos when parking them at boot (limits inrush current).
#define BOOT_SERVO_STAGGER_MS 40
#define DRIVE_LEAD_MS         1000
#define SONG_GAP_MS           5000    // pause between songs (servos at zero)
#define NOTE_END_TAIL_MS      250    // quiet time after the last note
#define MAX_NOTE_EVENTS       6000    // on+off events kept in RAM (8 bytes each)

// Per-servo play swing override in degrees from zero, indexed by PHYSICAL
// slot (index 0 = 0x40 ch1). 0 = use NOTE_SERVO_PLAY_DEG.
// Overridden: slots 1, 22, 26, 27, 28, 29 -> 80 degrees.
const uint8_t NOTE_SERVO_PLAY_DEG_OVERRIDE[NOTE_SERVO_COUNT] = {
  80, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0,80, 0, 0, 0,80,80,80,80, 0
};

// Flip to 1 if "clockwise" moves the wrong way on your horns.
#define NOTE_SERVO_CW_POSITIVE 1

// Per-servo direction fix (1 = reverse), indexed by PHYSICAL slot (index 0 = 0x40 ch1).
// Servos 1-20 are mounted the opposite way to 21-30.
const uint8_t NOTE_SERVO_INVERT[NOTE_SERVO_COUNT] = {
  1,1,1,1,1,1,1,1,1,1,
  0,0,0,0,0,0,0,0,0,0,
  0,0,0,0,0,0,0,0,0,0
};


// ============================================================
// TIMING
// ============================================================

const unsigned long FILENAME_SCROLL_INTERVAL_MS = 50;
const unsigned long START_PAUSE_MS              = 1500;
const unsigned long END_PAUSE_MS                = 1500;
const unsigned long PROGRESS_INTERVAL_MS        = 100;
const unsigned long DISPLAY_INTERVAL_MS         = 100;
const unsigned long RECONNECT_INTERVAL_MS       = 5000;

// After this many consecutive failed reconnect attempts, do a full
// WiFi stack reset (WiFi.disconnect + WiFi.begin) instead of just
// WiFi.reconnect(), which can get permanently stuck after long uptimes.
const int WIFI_RECONNECT_MAX_ATTEMPTS = 10;


// ============================================================
// QUEUE / PLAYLISTS
// ============================================================

#define MAX_QUEUE_LEN        50     // upcoming songs held on the device
#define PLAY_HISTORY_LEN     10     // songs remembered for Prev
#define PLAYLISTS_MAX_BYTES  8192   // size cap for /playlists.json
#define PLAYLISTS_PATH       "/playlists.json"
#define PLAYLISTS_TMP_PATH   "/playlists.tmp"


// ============================================================
// BOOT
// ============================================================

// How long setup() waits for the first WiFi association before carrying on.
// maintainWiFi() keeps retrying silently after this.
const unsigned long WIFI_BOOT_TIMEOUT_MS = 15000;
