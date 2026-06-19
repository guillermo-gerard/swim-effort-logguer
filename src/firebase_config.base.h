#pragma once

#define WIFI_SSID "YOUR_WIFI_SSID"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"

#define FIREBASE_API_KEY "YOUR_FIREBASE_API_KEY"
#define FIREBASE_PROJECT_ID "YOUR_FIREBASE_PROJECT_ID"
#define FIREBASE_AUTH_EMAIL "YOUR_FIREBASE_EMAIL"
#define FIREBASE_AUTH_PASSWORD "YOUR_FIREBASE_PASSWORD"

// Optionally set a timezone offset in seconds and DST seconds if you want local timestamps.
#define NTP_TIMEZONE_OFFSET 0
#define NTP_DAYLIGHT_OFFSET 0

// Pool / training location for live outdoor weather (Open-Meteo, no API key needed).
// Set these to the latitude / longitude of your pool. Example below is Buenos Aires.
#define WEATHER_LAT "-34.60"
#define WEATHER_LON "-58.38"
