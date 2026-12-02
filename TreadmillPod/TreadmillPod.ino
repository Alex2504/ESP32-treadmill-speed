/*
  Treadmill Foot Pod
  ESP32 (ELEGOO WROOM-32) + KY-033 / TCRT5000 reflective IR sensor

  A strip of white/reflective tape on the belt passes the sensor once per lap.
  We time the laps, compute belt speed, and broadcast it over Bluetooth Low Energy
  as a standard "Running Speed and Cadence" (RSC) foot pod, so a Garmin watch
  can pair with it like any other foot pod.

  Wiring:
    KY-033 VCC  -> ESP32 3V3   (NOT 5V: keeps the signal at 3.3 V)
    KY-033 GND  -> ESP32 GND
    KY-033 OUT  -> ESP32 GPIO 27

  Library needed (Arduino IDE > Library Manager): "NimBLE-Arduino" by h2zero, version 2.x
  Serial Monitor: 115200 baud, line ending "New Line". Type  h  for the menu.
*/

#include <NimBLEDevice.h>
#include <Preferences.h>

// ---------------- Pins ----------------
const int SENSOR_PIN = 27;
const int LED_PIN    = 2;     // on-board blue LED mirrors the sensor (for alignment)

// ---------------- Timing ----------------
// Debounce: a real lap can never be shorter than  belt length / max belt speed.
// Any falling edge sooner than LOCKOUT_FRACTION of that is physically impossible,
// so it must be comparator chatter (leading OR trailing edge of the tape).
const float    MAX_SPEED_KMH    = 25.0;   // fastest any treadmill belt will go
const float    LOCKOUT_FRACTION = 0.8;    // lockout = 80% of the shortest possible lap
const uint32_t MIN_LOCKOUT_US   = 50000;  // never lock out less than 50 ms
const uint32_t TIMEOUT_US = 3000000;  // no lap for 3 s  => belt is stopped
const uint32_t NOTIFY_MS  = 1000;     // send a measurement to the watch once per second

// ---------------- Bluetooth numbers (official 16-bit UUIDs) ----------------
const uint16_t UUID_RSC_SERVICE     = 0x1814;  // Running Speed and Cadence service
const uint16_t UUID_RSC_MEASUREMENT = 0x2A53;  // the live data (notify)
const uint16_t UUID_RSC_FEATURE     = 0x2A54;  // what optional fields we support (read)
const uint16_t UUID_SENSOR_LOCATION = 0x2A5D;  // where the sensor "is worn" (read)
const uint16_t UUID_DEVICE_INFO     = 0x180A;  // Device Information service
const uint16_t UUID_MANUFACTURER    = 0x2A29;  // Manufacturer Name string
const uint16_t APPEARANCE_RUNNING_SENSOR = 0x0440;  // "Running Walking Sensor" icon/category

const char* DEVICE_NAME = "Treadmill Pod";

// ---------------- Settings stored in NVS (survive power-off) ----------------
Preferences prefs;
float   beltLengthM        = 3.00;  // total belt loop length in metres  (command: L)
uint8_t cadencePlaceholder = 0;     // cadence value sent to the watch   (command: cad)

// ---------------- Shared between the interrupt and loop() ----------------
volatile uint32_t lastMarkUs = 0;   // micros() of the last tape pass
volatile uint32_t periodUs   = 0;   // time of the last full lap
volatile uint32_t lapCount   = 0;   // laps since power-on (or reset)
volatile uint32_t minGapUs   = 100000;  // debounce lockout, set by updateLockout()
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

// ---------------- Runtime state ----------------
float simKmh  = 0;      // > 0 = send a fake speed (testing the watch at the desk)
bool  lapTest = false;  // print every lap as it happens
NimBLEServer*         bleServer      = nullptr;
NimBLECharacteristic* rscMeasurement = nullptr;
String inputLine;

// =====================================================================
//  Interrupt: runs the instant the tape arrives (signal goes HIGH -> LOW)
// =====================================================================
void IRAM_ATTR onMark() {
  uint32_t now = micros();
  portENTER_CRITICAL_ISR(&mux);
  uint32_t gap = now - lastMarkUs;
  if (gap >= minGapUs) {                    // a real lap, not chatter
    if (lastMarkUs != 0) periodUs = gap;    // need two passes to know a period
    lastMarkUs = now;
    lapCount++;
  }
  portEXIT_CRITICAL_ISR(&mux);
}

// =====================================================================
//  Settings in NVS
// =====================================================================
void loadSettings() {
  prefs.begin("pod", false);
  beltLengthM        = prefs.getFloat("belt", 3.00f);
  cadencePlaceholder = prefs.getUChar("cad", 0);
  prefs.end();
}

void saveSettings() {            // called ONLY when a setting changes
  prefs.begin("pod", false);
  prefs.putFloat("belt", beltLengthM);
  prefs.putUChar("cad", cadencePlaceholder);
  prefs.end();
}

// Recalculate the debounce lockout from the belt length (call after it changes)
void updateLockout() {
  float shortestLapS = beltLengthM / (MAX_SPEED_KMH / 3.6f);
  uint32_t us = (uint32_t)(shortestLapS * LOCKOUT_FRACTION * 1e6f);
  if (us < MIN_LOCKOUT_US) us = MIN_LOCKOUT_US;
  portENTER_CRITICAL(&mux);
  minGapUs = us;
  portEXIT_CRITICAL(&mux);
}

// =====================================================================
//  Speed
// =====================================================================
float measuredSpeedMps() {
  portENTER_CRITICAL(&mux);
  uint32_t p     = periodUs;
  uint32_t since = micros() - lastMarkUs;
  if (p != 0 && since > TIMEOUT_US) {       // belt stopped: forget the old period
    periodUs = 0;
    p = 0;
  }
  portEXIT_CRITICAL(&mux);

  if (p == 0) return 0;
  // If the current lap is already taking longer than the last one, the belt is
  // slowing down: use the longer time so the speed falls smoothly instead of freezing.
  uint32_t effective = (since > p) ? since : p;
  return beltLengthM / (effective / 1e6f);
}

float speedToSendMps() {
  return (simKmh > 0) ? simKmh / 3.6f : measuredSpeedMps();
}

// =====================================================================
//  Bluetooth
// =====================================================================
class PodServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* server, NimBLEConnInfo& info) override {
    Serial.printf("[BLE] Watch connected: %s\n", info.getAddress().toString().c_str());
  }
  void onDisconnect(NimBLEServer* server, NimBLEConnInfo& info, int reason) override {
    Serial.printf("[BLE] Disconnected (reason %d), advertising again\n", reason);
    NimBLEDevice::startAdvertising();
  }
};

void setupBle() {
  NimBLEDevice::init(DEVICE_NAME);
  bleServer = NimBLEDevice::createServer();
  bleServer->setCallbacks(new PodServerCallbacks());

  // --- Running Speed and Cadence service ---
  NimBLEService* rsc = bleServer->createService(NimBLEUUID(UUID_RSC_SERVICE));

  rscMeasurement = rsc->createCharacteristic(NimBLEUUID(UUID_RSC_MEASUREMENT),
                                             NIMBLE_PROPERTY::NOTIFY);

  NimBLECharacteristic* feature = rsc->createCharacteristic(NimBLEUUID(UUID_RSC_FEATURE),
                                                            NIMBLE_PROPERTY::READ);
  uint8_t featureBits[2] = {0x04, 0x00};   // bit 2: walking/running status supported
  feature->setValue(featureBits, sizeof(featureBits));

  NimBLECharacteristic* location = rsc->createCharacteristic(NimBLEUUID(UUID_SENSOR_LOCATION),
                                                             NIMBLE_PROPERTY::READ);
  uint8_t loc = 1;                         // 1 = "top of shoe"
  location->setValue(&loc, 1);
  rsc->start();

  // --- Device Information service (some watches like to see it) ---
  NimBLEService* dis = bleServer->createService(NimBLEUUID(UUID_DEVICE_INFO));
  NimBLECharacteristic* manu = dis->createCharacteristic(NimBLEUUID(UUID_MANUFACTURER),
                                                         NIMBLE_PROPERTY::READ);
  const char* maker = "DIY";
  manu->setValue((const uint8_t*)maker, strlen(maker));
  dis->start();

  // --- Advertising: "I'm a running sensor offering the RSC service" ---
  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  adv->setName(DEVICE_NAME);
  adv->setAppearance(APPEARANCE_RUNNING_SENSOR);
  adv->addServiceUUID(NimBLEUUID(UUID_RSC_SERVICE));
  adv->enableScanResponse(true);
  adv->start();
  Serial.println("[BLE] Advertising as \"Treadmill Pod\"");
}

// RSC Measurement packet (4 bytes):
//   [0] flags   bit 2 = 1 running / 0 walking   (no stride length, no total distance)
//   [1] speed low byte  } unsigned 16-bit, unit = 1/256 m/s, little-endian
//   [2] speed high byte }
//   [3] cadence, steps per minute
void sendToWatch() {
  float mps = speedToSendMps();
  uint16_t speedRaw = (uint16_t)(mps * 256.0f + 0.5f);

  uint8_t flags = 0;
  if (mps >= 2.0f) flags |= 0x04;   // faster than 7.2 km/h -> "running"

  uint8_t pkt[4];
  pkt[0] = flags;
  pkt[1] = speedRaw & 0xFF;
  pkt[2] = speedRaw >> 8;
  pkt[3] = cadencePlaceholder;

  rscMeasurement->setValue(pkt, sizeof(pkt));
  rscMeasurement->notify();
}

// =====================================================================
//  Serial calibration menu
// =====================================================================
void printHelp() {
  Serial.println();
  Serial.println("=== Treadmill Pod menu ===");
  Serial.println("  s          status");
  Serial.println("  t          lap test on/off (prints every tape pass)");
  Serial.println("  L 3.05     set belt loop length in metres (saved)");
  Serial.println("  d 10.0     compare: type what the treadmill display shows (km/h)");
  Serial.println("  cad 0      cadence value sent to the watch (saved)");
  Serial.println("  sim 10.0   send a fake speed in km/h to test the watch (sim 0 = off)");
  Serial.println("  r          reset lap counter");
  Serial.println("  h          this help");
  Serial.println();
}

void printStatus() {
  portENTER_CRITICAL(&mux);
  uint32_t laps = lapCount;
  portEXIT_CRITICAL(&mux);
  float kmh = measuredSpeedMps() * 3.6f;

  Serial.println();
  Serial.printf("Belt length : %.3f m\n", beltLengthM);
  Serial.printf("Debounce    : %lu ms lockout (max %.0f km/h)\n",
                (unsigned long)(minGapUs / 1000), MAX_SPEED_KMH);
  Serial.printf("Laps        : %lu  (%.1f m)\n", (unsigned long)laps, laps * beltLengthM);
  Serial.printf("Sensor speed: %.2f km/h\n", kmh);
  if (kmh > 0.5f) {
    float paceMin = 60.0f / kmh;   // minutes per km
    int m = (int)paceMin;
    int s = (int)((paceMin - m) * 60.0f + 0.5f);
    if (s == 60) { m++; s = 0; }
    Serial.printf("Pace        : %d:%02d /km\n", m, s);
  }
  Serial.printf("Cadence sent: %u\n", cadencePlaceholder);
  Serial.printf("Simulation  : %s\n", simKmh > 0 ? String(simKmh, 1).c_str() : "off");
  Serial.printf("Watch       : %s\n", bleServer->getConnectedCount() > 0 ? "connected" : "not connected");
  Serial.println();
}

void runCommand(String line) {
  line.trim();
  int space  = line.indexOf(' ');
  String cmd = (space < 0) ? line : line.substring(0, space);
  String arg = (space < 0) ? ""   : line.substring(space + 1);
  cmd.toLowerCase();
  arg.trim();
  bool  hasArg = arg.length() > 0;
  float value  = arg.toFloat();

  if (cmd == "h" || cmd == "help" || cmd == "?") {
    printHelp();
  } else if (cmd == "s") {
    printStatus();
  } else if (cmd == "t") {
    lapTest = !lapTest;
    Serial.printf("Lap test %s\n", lapTest ? "ON: pass the tape and watch the count" : "OFF");
  } else if (cmd == "l") {
    if (!hasArg || value < 0.5f || value > 10.0f) {
      Serial.println("Usage: L 3.05   (whole belt loop, in metres)");
      return;
    }
    beltLengthM = value;
    saveSettings();
    updateLockout();
    Serial.printf("Belt length set to %.3f m and saved. Debounce lockout now %lu ms.\n",
                  beltLengthM, (unsigned long)(minGapUs / 1000));
  } else if (cmd == "d") {
    if (!hasArg || value <= 0) {
      Serial.println("Usage: d 10.0   (the speed the treadmill display shows, km/h)");
      return;
    }
    float measured = measuredSpeedMps() * 3.6f;
    if (measured <= 0) {
      Serial.println("No belt speed yet: start the treadmill and wait a few laps.");
      return;
    }
    float err = (value - measured) / measured * 100.0f;
    Serial.printf("Display %.2f km/h, sensor %.2f km/h -> display reads %+.1f%% %s\n",
                  value, measured, err, err >= 0 ? "high" : "low");
  } else if (cmd == "cad") {
    if (!hasArg || value < 0 || value > 255) {
      Serial.println("Usage: cad 0   (0..255 steps per minute)");
      return;
    }
    cadencePlaceholder = (uint8_t)value;
    saveSettings();
    Serial.printf("Cadence placeholder set to %u and saved.\n", cadencePlaceholder);
  } else if (cmd == "sim") {
    simKmh = (value > 0) ? value : 0;
    if (simKmh > 0) Serial.printf("SIMULATION: sending %.1f km/h to the watch\n", simKmh);
    else            Serial.println("Simulation off: sending the real sensor speed");
  } else if (cmd == "r") {
    portENTER_CRITICAL(&mux);
    lapCount = 0;
    portEXIT_CRITICAL(&mux);
    Serial.println("Lap counter reset.");
  } else {
    Serial.printf("Unknown command '%s'. Type h for help.\n", cmd.c_str());
  }
}

void handleSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (inputLine.length() > 0) runCommand(inputLine);
      inputLine = "";
    } else if (inputLine.length() < 40) {
      inputLine += c;
    }
  }
}

// =====================================================================
//  Arduino entry points
// =====================================================================
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\nTreadmill Pod starting...");

  loadSettings();
  updateLockout();

  pinMode(LED_PIN, OUTPUT);
  pinMode(SENSOR_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(SENSOR_PIN), onMark, FALLING);

  setupBle();
  printStatus();
  printHelp();
}

void loop() {
  // 1. LED on while the tape is under the sensor
  digitalWrite(LED_PIN, digitalRead(SENSOR_PIN) == LOW);

  // 2. Menu commands from the Serial Monitor
  handleSerial();

  // 3. Lap test printout
  static uint32_t lastShownLap = 0;
  if (lapTest) {
    portENTER_CRITICAL(&mux);
    uint32_t laps = lapCount;
    uint32_t p    = periodUs;
    portEXIT_CRITICAL(&mux);
    if (laps != lastShownLap) {
      lastShownLap = laps;
      if (p > 0) Serial.printf("Lap %lu   period %.3f s   -> %.2f km/h\n",
                               (unsigned long)laps, p / 1e6f, beltLengthM / (p / 1e6f) * 3.6f);
      else       Serial.printf("Lap %lu   (first pass, no period yet)\n", (unsigned long)laps);
    }
  }

  // 4. Send to the watch once per second
  static uint32_t lastNotify = 0;
  if (millis() - lastNotify >= NOTIFY_MS) {
    lastNotify = millis();
    if (bleServer->getConnectedCount() > 0) sendToWatch();
  }
}
