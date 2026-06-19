# Swim Effort Logger

ESP32-based tethered swim effort logger with HX711 load cell, OLED display, multi-button menu,
DS18B20 water temperature, live outdoor weather, and Firebase **Realtime Database** persistence with
a phone-friendly web dashboard.

The swimmer swims against a tether (endless pool / bungee). The device measures pull force, counts
strokes, estimates distance/power, and tracks layered timers — while a phone webapp selects *who* is
swimming and shows everything live.

## Features

- Periodic effort logging from a load cell via HX711
- Real session state machine: **start / pause / resume / stop** with physical buttons
- **Switch swim style on the fly**; per-style splits (time, strokes, distance, work) bank automatically
- Layered timers: **session total**, **effective (moving) time**, and a **partial** that resets on each
  style switch
- Rich metrics: strokes, approximate distance, force/effort, power, **stroke rate**, **pace (min/100 m)**,
  **SWOLF**, and **calorie estimate**
- **Water temperature** via DS18B20, and **live outdoor weather** (air temp, wind, conditions) from
  [Open-Meteo](https://open-meteo.com) — free, no API key
- **Phone picks the active swimmer** from a shared roster; sessions are tagged and stored per swimmer
- Firebase Realtime Database persistence (free Spark plan — no billing/credit card required)
- Firebase-hosted web app: realtime live view, roster management, and per-swimmer history with splits

## Hardware & wiring

Board: ESP32 DevKit (`esp32dev` / ESP-WROOM-32, 38-pin NodeMCU-32S style). This board prints the
**GPIO number** next to each pin (e.g. the pin marked `G32` is GPIO 32) — it does **not** use
`D0`–`D8` names (those belong to ESP8266 boards). So the "Board label" column below is exactly what
is silk-screened next to the header pin you solder to. All pins are verified always-usable (no flash,
strapping, or input-only conflicts).

| Component            | Signal      | Board label | GPIO | Notes |
|----------------------|-------------|-------------|------|-------|
| HX711 load cell amp  | DOUT        | `G19`       | 19   | |
| HX711 load cell amp  | SCK         | `G18`       | 18   | |
| SSD1306 OLED         | SDA         | `G21`       | 21   | I2C, addr `0x3C` |
| SSD1306 OLED         | SCL         | `G22`       | 22   | |
| Button — Up          | to GND      | `G32`       | 32   | `INPUT_PULLUP` |
| Button — Down        | to GND      | `G33`       | 33   | `INPUT_PULLUP` |
| Button — Select      | to GND      | `G25`       | 25   | `INPUT_PULLUP` |
| Button — Start/Stop  | to GND      | `G26`       | 26   | `INPUT_PULLUP` |
| Button — Pause       | to GND      | `G27`       | 27   | `INPUT_PULLUP` |
| DS18B20 water temp   | DATA        | `G4`        | 4    | **4.7 kΩ pull-up from DATA to 3V3** |
| Status LED           | —           | `G2`        | 2    | onboard LED |

Each button wires one leg to its board pin (e.g. `G32`) and the other to GND; internal pull-ups are
enabled in firmware. DS18B20: VDD→3V3, GND→GND, DATA→`G4` with the 4.7 kΩ pull-up resistor.

Free pins for future use: `G5`, `G13`, `G14`, `G16`, `G17`, `G23`.

## Button controls

| Button       | In menu                    | Running                        | Paused      |
|--------------|----------------------------|--------------------------------|-------------|
| Up / Down    | change highlighted field   | previous / next style (banks split, resets partial) | — |
| Select       | move to next menu field    | cycle display page (Main / Timers / Conditions)     | — |
| Start/Stop   | start session              | stop & save session            | stop & save |
| Pause        | —                          | pause                          | resume      |

## Project Structure

- `platformio.ini` — PlatformIO build configuration for ESP32
- `src/main.cpp` — ESP32 firmware logic
- `src/firebase_config.h` — Wi-Fi, Firebase, and weather location settings
- `webapp/` — Firebase-hosted web application (live view + roster + history)
- `firebase.json` / `.firebaserc` — Firebase Hosting configuration

## Firebase Realtime Database layout

```
/users/{deviceUid}/
  roster/{swimmerId}        = { name, createdAt }
  activeSwimmer             = { id, name, updatedAt }     # written by phone, read by ESP32
  live                      = { swimmer, style, state, totalMs, effectiveMs, partialMs,
                                strokes, distanceM, powerW, strokeRate, paceSecPer100m,
                                swolf, calories, waterTempC, airTempC, windKph, weatherCode }
  swimmers/{swimmerId}/sessions/{autoId} = {
      startedAt, endedAt, swimmerName,
      totals:{ totalMs, effectiveMs, restMs, strokes, distanceM, workJ, calories, avgPowerW, peakForceN },
      styleSplits:{ Freestyle:{ ms, effectiveMs, strokes, distanceM, workJ }, ... },
      conditions:{ waterTempC, airTempC, windKph, weatherCode } }
```

The ESP32 keeps a single overwritten `live` node for realtime viewing and writes **one session
summary** on stop — far lighter than streaming a record every 2 s.

### Recommended security rules

The phone logs in with the **same shared device account** the ESP32 uses, so per-user rules work:

```json
{
  "rules": {
    "users": {
      "$uid": {
        ".read": "$uid === auth.uid",
        ".write": "$uid === auth.uid"
      }
    }
  }
}
```

## Setup

1. Install PlatformIO in VS Code.
2. In `src/firebase_config.h`, set your Wi-Fi, Firebase auth email/password, `FIREBASE_DATABASE_URL`,
   and `WEATHER_LAT` / `WEATHER_LON` (your pool location).
3. Wire the HX711, OLED, 5 buttons, and DS18B20 as in the table above.
4. Build and upload the firmware with PlatformIO (`pio run -t upload`).
5. In the Firebase console, enable **Realtime Database** and **Authentication** (Email/Password), and
   create the device user account.
6. The web app's Firebase config is already filled in `webapp/app.js`; deploy with
   `firebase deploy --only hosting`.
7. On your phone, open the hosted site, log in with the device account, add swimmers to the roster,
   and tap **Set active** to choose who is swimming.

## Notes

- The firmware uses the Realtime Database REST API and auto re-authenticates if the token expires.
- Calibrate the load cell scale factor (`scale.set_scale(...)` in `src/main.cpp`) for your sensor.
- Tunables (SWOLF segment, calorie efficiency, weather refresh, swimmer poll interval) are `#define`s
  at the top of `src/main.cpp`.
