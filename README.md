# Swim Effort Logger

ESP32-based tethered swim effort logger with HX711 load cell, OLED display, button-based menu, and Firebase Firestore persistence.

## Features

- Periodic effort logging from a load cell via HX711
- Swim style selection and goal configuration using buttons + OLED
- Approximate distance tracking based on user-configured stroke length
- Power estimation, rest time tracking, stroke counting, and session logging
- Firebase Firestore persistence for cloud storage
- Firebase-hosted web application for authentication and data viewing

## Project Structure

- `platformio.ini` — PlatformIO build configuration for ESP32
- `src/main.cpp` — ESP32 firmware logic
- `src/firebase_config.h` — Firebase and Wi-Fi placeholders
- `webapp/` — Firebase-hosted web application
- `firebase.json` / `.firebaserc` — Firebase Hosting configuration

## Setup

1. Install PlatformIO in VS Code.
2. Configure `src/firebase_config.h` with your Wi-Fi and Firebase settings.
3. Wire the HX711, OLED, and buttons to the ESP32 as defined in `src/main.cpp`.
4. Build and upload the firmware using PlatformIO.
5. Initialize Firebase in your Firebase console with Firestore and Hosting enabled.
6. Update `.firebaserc` and `webapp/index.html` with your Firebase config.
7. Deploy the web app with `firebase deploy --only hosting`.

## Notes

- The firmware uses Firestore REST APIs for cloud persistence.
- The web app uses Firebase Authentication and Firestore to display swim sessions.
- For best results, calibrate the load cell scale factor in firmware for your specific sensor.
