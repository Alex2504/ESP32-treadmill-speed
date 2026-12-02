# ESP32 Treadmill Speed – Bluetooth Foot Pod

Measures the real belt speed of a treadmill with an infrared reflective sensor and
broadcasts it over Bluetooth Low Energy as a standard **Running Speed and Cadence (RSC)**
foot pod, so a Garmin watch (or any RSC-capable device) can use it for treadmill runs.

> **Status:** compiles and runs on an ESP32 WROOM-32. Bluetooth confirmed with a Garmin
> fenix 8 (`sim 10` → 6:00 /km). The belt sensor has not been tested on a treadmill yet.

## How it works

A strip of white or reflective tape on the (dark) belt passes under a TCRT5000 sensor
once per belt revolution. The ESP32 times each lap with an interrupt:

```
speed (m/s) = belt loop length / lap time
```

**Debouncing:** the sensor's comparator chatters as each edge of the tape passes. Because a
real lap can never be shorter than `belt length / 25 km/h`, any falling edge within 80 % of
that time after an accepted lap is ignored. This lockout is recalculated whenever the belt
length changes, and it also filters the trailing-edge chatter at very low belt speeds.

The only calibration value is the **belt loop length**, stored in the ESP32's NVS flash
(`Preferences`), so it survives power-off. The board has no OS or filesystem, so it is
safe to just pull the plug.

## Hardware

| Part | Notes |
|---|---|
| ESP32 dev board (ESP-WROOM-32) | e.g. ELEGOO USB-C, CP2102 USB-serial |
| KY-033 / TCRT5000 IR reflective module | digital output, LOW when reflection seen |
| White or reflective tape | 2–5 cm strip across the belt |
| Jumper wires, USB power supply | any phone charger works |

### Wiring

| KY-033 | ESP32 |
|---|---|
| VCC | **3V3** (not 5V – the ESP32 pins are 3.3 V only) |
| GND | GND |
| OUT / S | GPIO 27 |

Mount the sensor 2–10 mm from the belt surface. Turn the module's potentiometer until its
LED is off over the belt and on over the tape. The module's LED shows the raw signal. The
ESP32's on-board blue LED (GPIO 2) blinks once (100 ms) for every lap that got through the
debounce, so you can see what is actually counted.

## Building

1. Arduino IDE → Boards Manager → install **esp32 by Espressif Systems**.
2. Library Manager → install **NimBLE-Arduino** by h2zero, version **2.x**.
3. Open `TreadmillPod/TreadmillPod.ino`, select **ESP32 Dev Module** and your port, upload.
   If the upload hangs on `Connecting...`, hold the **BOOT** button.

## Phone terminal (no PC needed)

The ESP32 also creates its own Wi-Fi hotspot:

- Network **TreadmillPod**, password **12345678**
- When you join it, the page should pop up by itself (captive portal). If it doesn't, open
  **http://192.168.4.1**.
- The page shows live speed, pace, laps and watch connection, a log of everything the
  firmware prints, a command box and quick buttons. It is the same menu as the Serial
  Monitor, and both terminals show the same output.
- Your phone may warn that the network has no internet. Choose to stay connected.

How it works: `WiFi.softAP` makes the ESP32 the access point, `WebServer` serves the page
(`WebPage.h`), and `DNSServer` answers every hostname with 192.168.4.1, which makes the
phone show its "sign in to network" popup. Every print goes through `out` (`TeeLog.h`), a
`Print` object that writes to USB serial and to a 4 KB ring buffer. The page polls
`/poll?from=N` twice per second for new text and sends commands with `/cmd?c=...`.

Wi-Fi and Bluetooth share the ESP32's 2.4 GHz radio and both stay on all the time.
The sketch is about 1.27 MB, which is too big for the default partition scheme. Choose
*Tools → Partition Scheme → Minimal SPIFFS (1.9MB APP with OTA/190KB SPIFFS)*. It has room
to grow and keeps the second app slot that over-the-air (OTA) updates need.

## Calibration menu (Serial Monitor, 115200 baud, line ending "New Line")

| Command | Action |
|---|---|
| `s` | status: speed, pace, laps, distance, watch connection |
| `t` | lap test on/off – prints every tape pass (check: exactly 1 per lap) |
| `L 3.05` | set belt loop length in metres (saved) |
| `d 10.0` | compare with the treadmill display (km/h) – shows how far off it is |
| `cad 0` | cadence value sent to the watch (saved) |
| `sim 10.0` | send a fake speed to test pairing without the treadmill (`sim 0` = off) |
| `r` | reset lap counter |
| `h` | help |

## Bluetooth details

- Advertises as **"Treadmill Pod"**, appearance *Running Walking Sensor* (0x0440).
- Service `0x1814` Running Speed and Cadence:
  - `0x2A53` RSC Measurement (notify, 1 Hz): `flags, speed (uint16, 1/256 m/s, little-endian), cadence (uint8)`
  - `0x2A54` RSC Feature (read): walking/running status supported
  - `0x2A5D` Sensor Location (read): top of shoe
- Service `0x180A` Device Information (manufacturer name).

The belt sensor cannot measure cadence, so a placeholder (default 0) is sent.
Total distance is not sent; the watch integrates speed.

## Suggested test order

1. Upload, type `s`.
2. `sim 10`, pair the watch as a foot pod, start a treadmill run → should show 6:00 /km.
3. Wire the sensor, `t`, pass the tape by hand → one count per pass.
4. Mount on the treadmill, measure the belt loop, `L <length>`, `sim 0`, compare with `d`.
5. Set the watch's foot pod calibration factor to 100 %.
