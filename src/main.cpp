#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <HX711.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <time.h>
#include <math.h>
#include "firebase_config.h"

// ---------- Display ----------
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_ADDRESS 0x3C

// ---------- Pins ----------
// Values are GPIO numbers, which on the ESP-WROOM-32 DevKit match the silk-screen
// labels directly: GPIO 32 is the pin printed "G32", etc. (see README wiring table).
#define HX711_DOUT 19 // board pin G19
#define HX711_SCK 18  // board pin G18
#define I2C_SDA 21    // board pin G21
#define I2C_SCL 22    // board pin G22

#define BTN_UP 32         // board pin G32
#define BTN_DOWN 33       // board pin G33
#define BTN_SELECT 25     // board pin G25
#define BTN_START_STOP 26 // board pin G26
#define BTN_PAUSE 27      // board pin G27
#define LED_STATUS 2      // board pin G2 (onboard LED)
#define ONE_WIRE_BUS 4    // board pin G4 - DS18B20 water temperature (needs 4.7k pull-up to 3V3)

// ---------- Tunables ----------
#define SAMPLE_INTERVAL_MS 2000
#define FORCE_THRESHOLD_N 8.0f
#define STROKE_DEBOUNCE_MS 450
#define WEATHER_REFRESH_MS 600000UL // 10 min
#define ACTIVE_POLL_MS 5000UL       // poll active swimmer every 5 s while in menu
#define SWOLF_SEGMENT_M 25.0f
#define CALORIE_EFFICIENCY 0.25f // ~25% mechanical efficiency of swimming

#define NUM_STYLES 5
#define NUM_GOALS 3
#define MENU_FIELDS 4
#define NUM_PAGES 3
#define STROKE_RING 48

HX711 scale;
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
WiFiClientSecure secureClient;
OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature waterSensor(&oneWire);

static const char *swimStyles[NUM_STYLES] = {"Freestyle", "Backstroke", "Breaststroke", "Butterfly", "Kickboard"};
static const char *goalTypes[NUM_GOALS] = {"Distance", "Time", "Calories"};

enum AppState
{
    MENU,
    RUNNING,
    PAUSED
};

// ---------- Serial logging ----------
// Every line is prefixed with the millis() timestamp and a category tag, e.g.
//   [   1234][WIFI ] connected, ip=192.168.0.42 rssi=-58
// Set LOG_ENABLED to 0 to strip all logging from the build.
#define LOG_ENABLED
#if LOG_ENABLED 0
#define LOG(tag, fmt, ...) Serial.printf("[%7lu][" tag "] " fmt "\n", (unsigned long)millis(), ##__VA_ARGS__)
#else
#define LOG(tag, fmt, ...)
#endif

// ---------- Simulation mode ----------
// When SIMULATE is 1, the firmware fakes the load cell (and water temp) and
// auto-runs demo sessions, so the full ESP -> Firebase -> webapp pipeline works
// with NO sensors and NO buttons wired. Set to 0 for real hardware.
#define SIMULATE 1
#define SIM_SESSION_MS 90000UL // each auto demo session lasts this long, then saves and restarts

const char *stateName(AppState s)
{
    return s == RUNNING ? "RUNNING" : (s == PAUSED ? "PAUSED" : "MENU");
}

#if SIMULATE
// Synthetic pull force: a ~3 s stroke cycle sweeping through the 8 N stroke
// threshold, plus a little noise, so strokes/distance/power look realistic.
float simForceN()
{
    float t = millis() / 1000.0f;
    float phase = sinf(2.0f * PI * t / 3.0f);
    float force = 28.0f + 26.0f * phase + (random(-150, 150) / 100.0f);
    return force < 0.0f ? 0.0f : force;
}
#endif

struct SessionConfig
{
    uint8_t styleIndex = 0;
    uint8_t goalType = 0;
    float goalValue = 500.0f;
    float strokeLengthCm = 120.0f;
};

struct StyleSplit
{
    uint32_t ms = 0;
    uint32_t effectiveMs = 0;
    uint16_t strokes = 0;
    float distanceM = 0.0f;
    float workJ = 0.0f;
};

struct SessionState
{
    AppState appState = MENU;

    uint32_t lastTickMs = 0;   // for pause-aware delta accumulation
    uint32_t lastSampleMs = 0; // load-cell sampling cadence
    uint32_t lastStrokeMs = 0;
    uint32_t segmentStartMs = 0; // value of totalMs when current style segment began

    bool moving = false;
    bool strokeActive = false;

    // Totals (pause-aware accumulators)
    uint32_t totalMs = 0;
    uint32_t effectiveMs = 0;
    uint16_t strokeCount = 0;
    float totalDistanceM = 0.0f;
    float totalWorkJ = 0.0f;

    float lastForceN = 0.0f;
    float peakForceN = 0.0f;

    uint8_t activeStyle = 0;
    StyleSplit splits[NUM_STYLES];

    String startedAtIso;
};

struct Weather
{
    float airTempC = NAN;
    float windKph = NAN;
    int code = -1;
    bool valid = false;
};

SessionConfig config;
SessionState state;
Weather weather;

String idToken;
String localId;
String activeSwimmerId;
String activeSwimmerName;

float waterTempC = NAN;
uint32_t lastWeatherMs = 0;
uint32_t lastActivePollMs = 0;

uint8_t menuField = 0;
uint8_t displayPage = 0;

const uint8_t btnPins[5] = {BTN_UP, BTN_DOWN, BTN_SELECT, BTN_START_STOP, BTN_PAUSE};
bool btnLatch[5] = {false, false, false, false, false};

uint32_t strokeRing[STROKE_RING] = {0};
uint8_t strokeRingHead = 0;

// ---------- Forward declarations ----------
void drawHeader(const String &title);
void drawMenu();
void drawSessionPage();
void drawStatus(const String &message);
void connectWiFi();
void syncTime();
String getIsoTimestamp();
bool firebaseSignIn();
bool rtdbRequest(const char *method, const String &path, const String &body, String *outResp);
void fetchActiveSwimmer();
bool fetchWeather();
void readWaterTemp();
bool uploadLive();
bool uploadSummary();
void onSample();
void tick();
void resetSession();
void startSession();
void pauseSession();
void resumeSession();
void stopSession();
void switchStyle(int dir);
void menuAdjust(int dir);
void processButtons();
float computePowerW();
float computePace();
float computeSwolf();
float computeCalories();
int computeStrokeRate();
String fmtClock(uint32_t ms);

// ---------- Display helpers ----------
void drawHeader(const String &title)
{
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(0, 0);
    display.println(title);
    display.drawLine(0, 10, SCREEN_WIDTH, 10, SSD1306_WHITE);
    display.setCursor(0, 14);
}

void drawStatus(const String &message)
{
    drawHeader("Status");
    display.setCursor(0, 24);
    display.println(message);
    display.display();
}

void drawMenu()
{
    drawHeader("Swim Effort Logger");
    display.printf("Swimmer: %s\n", activeSwimmerName.length() ? activeSwimmerName.c_str() : "(set on phone)");
    display.printf("%s Style: %s\n", menuField == 0 ? ">" : " ", swimStyles[config.styleIndex]);
    display.printf("%s Goal: %s %.0f\n", menuField == 1 || menuField == 2 ? ">" : " ", goalTypes[config.goalType], config.goalValue);
    display.printf("%s Stroke: %.0f cm\n", menuField == 3 ? ">" : " ", config.strokeLengthCm);
    display.setCursor(0, 54);
    display.print("START=go SEL=field");
    display.display();
}

void drawSessionPage()
{
    String who = activeSwimmerName.length() ? activeSwimmerName : String("Swimmer");
    uint32_t partialMs = state.totalMs - state.segmentStartMs;

    if (displayPage == 0)
    {
        drawHeader(who + " - " + swimStyles[state.activeStyle]);
        display.printf("Force: %.1f N\n", state.lastForceN);
        display.printf("Power: %.1f W\n", computePowerW());
        display.printf("Strokes: %u\n", state.strokeCount);
        display.printf("Dist: %.1f m\n", state.totalDistanceM);
    }
    else if (displayPage == 1)
    {
        drawHeader("Timers");
        display.printf("Total: %s\n", fmtClock(state.totalMs).c_str());
        display.printf("Moving: %s\n", fmtClock(state.effectiveMs).c_str());
        display.printf("Partial: %s\n", fmtClock(partialMs).c_str());
        display.printf("Rate: %d spm\n", computeStrokeRate());
    }
    else
    {
        drawHeader("Conditions");
        if (!isnan(waterTempC))
            display.printf("Water: %.1f C\n", waterTempC);
        else
            display.printf("Water: --\n");
        if (weather.valid && !isnan(weather.airTempC))
            display.printf("Air: %.1f C  W:%.0f\n", weather.airTempC, weather.windKph);
        else
            display.printf("Air: --\n");
        display.printf("Pace: %s/100m\n", fmtClock((uint32_t)(computePace() * 1000)).c_str());
        display.printf("SWOLF:%.0f  %.0fkc\n", computeSwolf(), computeCalories());
    }

    if (state.appState == PAUSED)
    {
        display.setCursor(0, 54);
        display.print("== PAUSED ==");
    }
    else
    {
        display.setCursor(0, 54);
        display.print("SEL=page UP/DN=style");
    }
    display.display();
}

// ---------- Wi-Fi / time ----------
void connectWiFi()
{
    LOG("WIFI", "connecting to SSID '%s'...", WIFI_SSID);
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    drawStatus("Connecting Wi-Fi...");
    uint32_t startMs = millis();
    uint8_t dots = 0;
    while (WiFi.status() != WL_CONNECTED)
    {
        delay(500);
        digitalWrite(LED_STATUS, !digitalRead(LED_STATUS));
        if (++dots % 4 == 0)
            LOG("WIFI", "still connecting... status=%d (%lus)", WiFi.status(), (unsigned long)((millis() - startMs) / 1000));
    }
    digitalWrite(LED_STATUS, HIGH);
    LOG("WIFI", "connected, ip=%s rssi=%d dBm (%lums)", WiFi.localIP().toString().c_str(), WiFi.RSSI(), (unsigned long)(millis() - startMs));
    drawStatus("Wi-Fi connected");
    delay(800);
}

void syncTime()
{
    LOG("TIME", "starting NTP sync (tz offset=%ds)...", NTP_TIMEZONE_OFFSET);
    configTime(NTP_TIMEZONE_OFFSET, NTP_DAYLIGHT_OFFSET, "pool.ntp.org", "time.google.com");
    drawStatus("Syncing time...");
    struct tm timeinfo;
    if (!getLocalTime(&timeinfo, 5000))
    {
        LOG("TIME", "NTP sync FAILED (will fall back to millis timestamps)");
        drawStatus("NTP sync failed");
        delay(1000);
        return;
    }
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &timeinfo);
    LOG("TIME", "synced, local time = %s", buf);
    drawStatus("Time synced");
    delay(500);
}

String getIsoTimestamp()
{
    struct tm timeinfo;
    if (!getLocalTime(&timeinfo))
    {
        return String(millis());
    }
    char buffer[32];
    strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &timeinfo);
    return String(buffer);
}

// ---------- Firebase auth ----------
bool firebaseSignIn()
{
    if (WiFi.status() != WL_CONNECTED)
    {
        connectWiFi();
    }

    secureClient.setInsecure();
    HTTPClient http;
    String url = "https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword?key=" FIREBASE_API_KEY;
    http.begin(secureClient, url);
    http.addHeader("Content-Type", "application/json");

    StaticJsonDocument<256> body;
    body["email"] = FIREBASE_AUTH_EMAIL;
    body["password"] = FIREBASE_AUTH_PASSWORD;
    body["returnSecureToken"] = true;
    String payload;
    serializeJson(body, payload);

    LOG("AUTH", "signing in as '%s'...", FIREBASE_AUTH_EMAIL);
    int httpCode = http.POST(payload);
    String response = http.getString();
    if (httpCode != HTTP_CODE_OK)
    {
        LOG("AUTH", "sign-in FAILED, http=%d resp=%s", httpCode, response.c_str());
        drawStatus("Firebase sign-in failed");
        http.end();
        return false;
    }

    StaticJsonDocument<512> doc;
    deserializeJson(doc, response);
    idToken = doc["idToken"].as<String>();
    localId = doc["localId"].as<String>();
    http.end();

    if (idToken.length() == 0 || localId.length() == 0)
    {
        LOG("AUTH", "invalid response, no idToken/localId. resp=%s", response.c_str());
        drawStatus("Invalid Firebase auth");
        return false;
    }

    LOG("AUTH", "signed in OK, localId=%s tokenLen=%u", localId.c_str(), idToken.length());
    drawStatus("Firebase signed in");
    delay(500);
    return true;
}

// ---------- Realtime Database REST (auto re-auth on 401) ----------
bool rtdbRequest(const char *method, const String &path, const String &body, String *outResp)
{
    if (idToken.length() == 0 || localId.length() == 0)
    {
        if (!firebaseSignIn())
            return false;
    }

    for (int attempt = 0; attempt < 2; attempt++)
    {
        secureClient.setInsecure();
        HTTPClient http;
        String url = String(FIREBASE_DATABASE_URL) + path + "?auth=" + idToken;
        http.begin(secureClient, url);
        http.addHeader("Content-Type", "application/json");

        int code;
        if (strcmp(method, "GET") == 0)
            code = http.GET();
        else if (strcmp(method, "PUT") == 0)
            code = http.sendRequest("PUT", body);
        else
            code = http.POST(body);

        if (code == 401 && attempt == 0)
        {
            LOG("RTDB", "%s %s -> 401, re-authenticating", method, path.c_str());
            http.end();
            idToken = "";
            if (!firebaseSignIn())
                return false;
            continue;
        }

        bool ok = (code == HTTP_CODE_OK || code == HTTP_CODE_CREATED);
        String resp = http.getString();
        if (ok)
            LOG("RTDB", "%s %s -> %d ok (%uB sent)", method, path.c_str(), code, body.length());
        else
            LOG("RTDB", "%s %s -> %d FAIL resp=%s", method, path.c_str(), code, resp.c_str());

        if (outResp)
            *outResp = resp;
        http.end();
        return ok;
    }
    return false;
}

void fetchActiveSwimmer()
{
    String resp;
    if (!rtdbRequest("GET", "/users/" + localId + "/activeSwimmer.json", "", &resp))
    {
        LOG("SWIM", "fetchActiveSwimmer: request failed");
        return;
    }
    if (resp == "null" || resp.length() == 0)
    {
        LOG("SWIM", "no active swimmer set (pick one on the phone)");
        return;
    }
    StaticJsonDocument<256> doc;
    if (deserializeJson(doc, resp))
    {
        LOG("SWIM", "failed to parse activeSwimmer: %s", resp.c_str());
        return;
    }
    String newName = doc["name"].as<String>();
    if (newName != activeSwimmerName)
        LOG("SWIM", "active swimmer -> '%s' (id=%s)", newName.c_str(), doc["id"].as<String>().c_str());
    activeSwimmerId = doc["id"].as<String>();
    activeSwimmerName = newName;
}

// ---------- Open-Meteo weather (no API key) ----------
bool fetchWeather()
{
    if (WiFi.status() != WL_CONNECTED)
        return false;

    secureClient.setInsecure();
    HTTPClient http;
    String url = String("https://api.open-meteo.com/v1/forecast?latitude=") + WEATHER_LAT +
                 "&longitude=" + WEATHER_LON +
                 "&current=temperature_2m,wind_speed_10m,weather_code";
    LOG("WX", "fetching weather for %s,%s ...", WEATHER_LAT, WEATHER_LON);
    http.begin(secureClient, url);
    int code = http.GET();
    if (code != HTTP_CODE_OK)
    {
        LOG("WX", "weather fetch FAILED, http=%d", code);
        http.end();
        return false;
    }
    String resp = http.getString();
    http.end();

    StaticJsonDocument<1024> doc;
    if (deserializeJson(doc, resp))
    {
        LOG("WX", "failed to parse weather JSON");
        return false;
    }
    JsonObject cur = doc["current"];
    weather.airTempC = cur["temperature_2m"] | NAN;
    weather.windKph = cur["wind_speed_10m"] | NAN; // Open-Meteo default unit: km/h
    weather.code = cur["weather_code"] | -1;
    weather.valid = true;
    LOG("WX", "air=%.1fC wind=%.1fkph code=%d", weather.airTempC, weather.windKph, weather.code);
    return true;
}

// ---------- DS18B20 water temperature (async, non-blocking) ----------
void readWaterTemp()
{
#if SIMULATE
    waterTempC = 24.5f + 1.5f * sinf(millis() / 40000.0f); // gentle ~23..26 C drift
    LOG("WATER", "SIM water = %.2f C", waterTempC);
    return;
#else
    float t = waterSensor.getTempCByIndex(0);
    if (t > -55.0f && t < 80.0f) // DEVICE_DISCONNECTED_C is -127
    {
        waterTempC = t;
        LOG("WATER", "DS18B20 = %.2f C", t);
    }
    else
    {
        LOG("WATER", "DS18B20 read invalid (%.1f) - sensor disconnected?", t);
    }
    waterSensor.requestTemperatures(); // kick next conversion, ready by next sample
#endif
}

// ---------- Derived metrics ----------
float computePowerW()
{
    float sec = state.effectiveMs / 1000.0f;
    if (sec < 1.0f)
        sec = max(1.0f, state.totalMs / 1000.0f);
    return state.totalWorkJ / sec;
}

float computePace() // seconds per 100 m (based on effective/moving time)
{
    if (state.totalDistanceM < 1.0f)
        return 0.0f;
    float sec = state.effectiveMs / 1000.0f;
    return sec / (state.totalDistanceM / 100.0f);
}

float computeSwolf() // seconds + strokes per SWOLF_SEGMENT_M, technique proxy
{
    if (state.totalDistanceM < 1.0f)
        return 0.0f;
    float seg = state.totalDistanceM / SWOLF_SEGMENT_M;
    float sec = state.effectiveMs / 1000.0f;
    return (sec / seg) + (state.strokeCount / seg);
}

float computeCalories()
{
    return state.totalWorkJ / CALORIE_EFFICIENCY / 4184.0f;
}

int computeStrokeRate() // strokes in the last 60 s == strokes per minute
{
    uint32_t now = millis();
    int c = 0;
    for (int i = 0; i < STROKE_RING; i++)
    {
        if (strokeRing[i] != 0 && (now - strokeRing[i]) <= 60000UL)
            c++;
    }
    return c;
}

String fmtClock(uint32_t ms)
{
    uint32_t s = ms / 1000;
    uint32_t m = s / 60;
    s %= 60;
    uint32_t h = m / 60;
    m %= 60;
    char b[16];
    if (h > 0)
        snprintf(b, sizeof(b), "%lu:%02lu:%02lu", (unsigned long)h, (unsigned long)m, (unsigned long)s);
    else
        snprintf(b, sizeof(b), "%lu:%02lu", (unsigned long)m, (unsigned long)s);
    return String(b);
}

// ---------- RTDB payloads ----------
bool uploadLive()
{
    DynamicJsonDocument doc(1024);
    doc["swimmer"] = activeSwimmerName;
    doc["swimmerId"] = activeSwimmerId;
    doc["style"] = swimStyles[state.activeStyle];
    doc["state"] = state.appState == RUNNING ? "running" : (state.appState == PAUSED ? "paused" : "idle");
    doc["totalMs"] = state.totalMs;
    doc["effectiveMs"] = state.effectiveMs;
    doc["partialMs"] = state.totalMs - state.segmentStartMs;
    doc["strokes"] = state.strokeCount;
    doc["distanceM"] = serialized(String(state.totalDistanceM, 2));
    doc["powerW"] = serialized(String(computePowerW(), 1));
    doc["forceN"] = serialized(String(state.lastForceN, 1));
    doc["peakForceN"] = serialized(String(state.peakForceN, 1));
    doc["strokeRate"] = computeStrokeRate();
    doc["paceSecPer100m"] = serialized(String(computePace(), 1));
    doc["swolf"] = serialized(String(computeSwolf(), 1));
    doc["calories"] = serialized(String(computeCalories(), 1));
    if (!isnan(waterTempC))
        doc["waterTempC"] = serialized(String(waterTempC, 1));
    if (weather.valid)
    {
        if (!isnan(weather.airTempC))
            doc["airTempC"] = serialized(String(weather.airTempC, 1));
        if (!isnan(weather.windKph))
            doc["windKph"] = serialized(String(weather.windKph, 1));
        doc["weatherCode"] = weather.code;
    }
    doc["updatedAt"] = getIsoTimestamp();

    String payload;
    serializeJson(doc, payload);
    LOG("LIVE", "%s %s | t=%s mov=%s str=%u %.1fm %.1fW rate=%d",
        stateName(state.appState), activeSwimmerName.c_str(),
        fmtClock(state.totalMs).c_str(), fmtClock(state.effectiveMs).c_str(),
        state.strokeCount, state.totalDistanceM, computePowerW(), computeStrokeRate());
    return rtdbRequest("PUT", "/users/" + localId + "/live.json", payload, nullptr);
}

bool uploadSummary()
{
    DynamicJsonDocument doc(3072);
    doc["startedAt"] = state.startedAtIso;
    doc["endedAt"] = getIsoTimestamp();
    doc["swimmerName"] = activeSwimmerName;
    doc["swimmerId"] = activeSwimmerId;

    JsonObject totals = doc.createNestedObject("totals");
    totals["totalMs"] = state.totalMs;
    totals["effectiveMs"] = state.effectiveMs;
    totals["restMs"] = state.totalMs > state.effectiveMs ? state.totalMs - state.effectiveMs : 0;
    totals["strokes"] = state.strokeCount;
    totals["distanceM"] = serialized(String(state.totalDistanceM, 2));
    totals["workJ"] = serialized(String(state.totalWorkJ, 1));
    totals["calories"] = serialized(String(computeCalories(), 1));
    totals["avgPowerW"] = serialized(String(computePowerW(), 1));
    totals["peakForceN"] = serialized(String(state.peakForceN, 1));

    JsonObject splits = doc.createNestedObject("styleSplits");
    for (int i = 0; i < NUM_STYLES; i++)
    {
        if (state.splits[i].ms == 0 && state.splits[i].strokes == 0)
            continue;
        JsonObject s = splits.createNestedObject(swimStyles[i]);
        s["ms"] = state.splits[i].ms;
        s["effectiveMs"] = state.splits[i].effectiveMs;
        s["strokes"] = state.splits[i].strokes;
        s["distanceM"] = serialized(String(state.splits[i].distanceM, 2));
        s["workJ"] = serialized(String(state.splits[i].workJ, 1));
    }

    JsonObject cond = doc.createNestedObject("conditions");
    if (!isnan(waterTempC))
        cond["waterTempC"] = serialized(String(waterTempC, 1));
    if (weather.valid)
    {
        if (!isnan(weather.airTempC))
            cond["airTempC"] = serialized(String(weather.airTempC, 1));
        if (!isnan(weather.windKph))
            cond["windKph"] = serialized(String(weather.windKph, 1));
        cond["weatherCode"] = weather.code;
    }

    String payload;
    serializeJson(doc, payload);
    String swimmer = activeSwimmerId.length() ? activeSwimmerId : String("unknown");
    LOG("SUMMARY", "saving session for '%s': total=%s moving=%s strokes=%u dist=%.1fm cal=%.0f (%uB)",
        activeSwimmerName.c_str(), fmtClock(state.totalMs).c_str(), fmtClock(state.effectiveMs).c_str(),
        state.strokeCount, state.totalDistanceM, computeCalories(), payload.length());
    return rtdbRequest("POST", "/users/" + localId + "/swimmers/" + swimmer + "/sessions.json", payload, nullptr);
}

// ---------- Session logic ----------
void onSample()
{
#if SIMULATE
    float forceN = simForceN();
    float forceKg = forceN / 9.80665f;
#else
    float forceKg = scale.get_units(5);
    float forceN = forceKg * 9.80665f;
#endif
    state.lastForceN = forceN;
    if (forceN > state.peakForceN)
        state.peakForceN = forceN;
    state.moving = forceN > FORCE_THRESHOLD_N;

    LOG("SAMPLE", "force=%.2fN (%.3fkg) moving=%s peak=%.1fN", forceN, forceKg, state.moving ? "yes" : "no", state.peakForceN);

    float strokeLengthM = config.strokeLengthCm / 100.0f;

    if (state.moving && !state.strokeActive && (millis() - state.lastStrokeMs) > STROKE_DEBOUNCE_MS)
    {
        state.strokeActive = true;
        state.strokeCount++;
        state.splits[state.activeStyle].strokes++;
        state.totalDistanceM += strokeLengthM;
        state.splits[state.activeStyle].distanceM += strokeLengthM;
        float w = forceN * strokeLengthM;
        state.totalWorkJ += w;
        state.splits[state.activeStyle].workJ += w;
        state.lastStrokeMs = millis();
        strokeRing[strokeRingHead] = millis();
        strokeRingHead = (strokeRingHead + 1) % STROKE_RING;
        LOG("STROKE", "#%u [%s] +%.2fm (total %.1fm) +%.1fJ rate=%d spm",
            state.strokeCount, swimStyles[state.activeStyle], strokeLengthM,
            state.totalDistanceM, w, computeStrokeRate());
    }

    if (!state.moving && state.strokeActive)
        state.strokeActive = false;
}

void tick() // pause-aware time accumulation, runs every loop
{
    uint32_t now = millis();
    uint32_t dt = now - state.lastTickMs;
    state.lastTickMs = now;
    if (state.appState != RUNNING)
        return;
    state.totalMs += dt;
    state.splits[state.activeStyle].ms += dt;
    if (state.moving)
    {
        state.effectiveMs += dt;
        state.splits[state.activeStyle].effectiveMs += dt;
    }
}

void resetSession()
{
    state.totalMs = 0;
    state.effectiveMs = 0;
    state.strokeCount = 0;
    state.totalDistanceM = 0.0f;
    state.totalWorkJ = 0.0f;
    state.lastForceN = 0.0f;
    state.peakForceN = 0.0f;
    state.moving = false;
    state.strokeActive = false;
    state.lastStrokeMs = 0;
    state.segmentStartMs = 0;
    for (int i = 0; i < NUM_STYLES; i++)
        state.splits[i] = StyleSplit();
    for (int i = 0; i < STROKE_RING; i++)
        strokeRing[i] = 0;
    strokeRingHead = 0;
}

void startSession()
{
    LOG("SESSION", "=== START requested ===");
    fetchActiveSwimmer();
#if SIMULATE
    if (activeSwimmerName.length() == 0)
    {
        activeSwimmerName = "Sim Swimmer";
        activeSwimmerId = "sim";
        LOG("SESSION", "no active swimmer - using '%s' for the demo", activeSwimmerName.c_str());
    }
#endif
    if (activeSwimmerName.length() == 0)
    {
        LOG("SESSION", "WARNING: starting with no active swimmer");
        drawStatus("No swimmer set.\nPick one on phone.");
        delay(1500);
    }
    resetSession();
    state.activeStyle = config.styleIndex;
    state.startedAtIso = getIsoTimestamp();
    state.appState = RUNNING;
    displayPage = 0;
    uint32_t now = millis();
    state.lastTickMs = now;
    state.lastSampleMs = now - SAMPLE_INTERVAL_MS; // sample immediately
    fetchWeather();
    lastWeatherMs = millis();
    LOG("SESSION", "RUNNING swimmer='%s' style=%s startedAt=%s",
        activeSwimmerName.c_str(), swimStyles[state.activeStyle], state.startedAtIso.c_str());
    drawStatus("Session started");
    delay(500);
}

void pauseSession()
{
    state.appState = PAUSED;
    LOG("SESSION", "PAUSED at total=%s", fmtClock(state.totalMs).c_str());
    uploadLive();
    drawStatus("Paused");
    delay(400);
}

void resumeSession()
{
    state.lastTickMs = millis();
    state.appState = RUNNING;
    LOG("SESSION", "RESUMED at total=%s", fmtClock(state.totalMs).c_str());
    drawStatus("Resumed");
    delay(400);
}

void stopSession()
{
    LOG("SESSION", "=== STOP requested, saving... ===");
    state.appState = MENU;
    drawStatus("Saving session...");
    bool ok = uploadSummary();
    uploadLive(); // flush an "idle" live snapshot so the webapp stops showing "running"
    LOG("SESSION", "stopped, save %s", ok ? "OK" : "FAILED");
    drawStatus(ok ? "Session saved" : "Save failed!");
    delay(800);
    menuField = 0;
}

void switchStyle(int dir)
{
    // Per-style accumulators keep banking automatically; we only move the pointer
    // and reset the on-screen "partial" segment timer.
    int n = (int)state.activeStyle + dir;
    while (n < 0)
        n += NUM_STYLES;
    state.activeStyle = (uint8_t)(n % NUM_STYLES);
    config.styleIndex = state.activeStyle;
    state.segmentStartMs = state.totalMs; // reset partial timer
    state.strokeActive = false;
    LOG("STYLE", "switched to %s, partial timer reset (total=%s)",
        swimStyles[state.activeStyle], fmtClock(state.totalMs).c_str());
    drawStatus(String("Style: ") + swimStyles[state.activeStyle]);
    delay(350);
}

void menuAdjust(int dir)
{
    switch (menuField)
    {
    case 0:
        config.styleIndex = (uint8_t)((config.styleIndex + dir + NUM_STYLES) % NUM_STYLES);
        break;
    case 1:
        config.goalType = (uint8_t)((config.goalType + dir + NUM_GOALS) % NUM_GOALS);
        break;
    case 2:
        config.goalValue = max(0.0f, config.goalValue + dir * 50.0f);
        break;
    case 3:
        config.strokeLengthCm = max(50.0f, config.strokeLengthCm + dir * 5.0f);
        break;
    }
}

// returns true exactly once per physical press (rising edge)
bool pressed(int i)
{
    bool down = digitalRead(btnPins[i]) == LOW;
    if (down && !btnLatch[i])
    {
        btnLatch[i] = true;
        return true;
    }
    if (!down)
        btnLatch[i] = false;
    return false;
}

void processButtons()
{
    bool up = pressed(0);
    bool down = pressed(1);
    bool sel = pressed(2);
    bool startStop = pressed(3);
    bool pause = pressed(4);

    if (up || down || sel || startStop || pause)
        LOG("BTN", "[%s] %s%s%s%s%s", stateName(state.appState),
            up ? "UP " : "", down ? "DOWN " : "", sel ? "SELECT " : "",
            startStop ? "START/STOP " : "", pause ? "PAUSE" : "");

    if (state.appState == MENU)
    {
        if (up)
            menuAdjust(-1);
        if (down)
            menuAdjust(+1);
        if (sel)
            menuField = (menuField + 1) % MENU_FIELDS;
        if (startStop)
            startSession();
    }
    else if (state.appState == RUNNING)
    {
        if (up)
            switchStyle(-1);
        if (down)
            switchStyle(+1);
        if (sel)
            displayPage = (displayPage + 1) % NUM_PAGES;
        if (pause)
            pauseSession();
        if (startStop)
            stopSession();
    }
    else // PAUSED
    {
        if (pause)
            resumeSession();
        if (startStop)
            stopSession();
    }
}

// ---------- Arduino entry points ----------
void setup()
{
    pinMode(BTN_UP, INPUT_PULLUP);
    pinMode(BTN_DOWN, INPUT_PULLUP);
    pinMode(BTN_SELECT, INPUT_PULLUP);
    pinMode(BTN_START_STOP, INPUT_PULLUP);
    pinMode(BTN_PAUSE, INPUT_PULLUP);
    pinMode(LED_STATUS, OUTPUT);

    Serial.begin(115200);
    delay(100);
    LOG("BOOT", "==============================================");
    LOG("BOOT", "Swim Effort Logger starting up");
    LOG("BOOT", "buttons UP=%d DOWN=%d SEL=%d START=%d PAUSE=%d", BTN_UP, BTN_DOWN, BTN_SELECT, BTN_START_STOP, BTN_PAUSE);
    LOG("BOOT", "HX711 DOUT=%d SCK=%d | DS18B20 pin=%d", HX711_DOUT, HX711_SCK, ONE_WIRE_BUS);

    Wire.begin(I2C_SDA, I2C_SCL);
    if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS))
    {
        LOG("BOOT", "FATAL: SSD1306 init failed at addr 0x%02X - halting", OLED_ADDRESS);
        Serial.println("SSD1306 allocation failed");
        while (true)
            ;
    }
    LOG("BOOT", "OLED ready");
    display.clearDisplay();
    display.display();

    scale.begin(HX711_DOUT, HX711_SCK);
#if SIMULATE
    LOG("BOOT", "HX711 read SKIPPED (SIMULATE on - faking load cell)");
#else
    scale.set_scale(2280.f);
    scale.tare();
    LOG("BOOT", "HX711 tared (scale factor 2280)");
#endif

    waterSensor.begin();
    waterSensor.setResolution(11);
    waterSensor.setWaitForConversion(false);
    waterSensor.requestTemperatures(); // prime first async conversion
    LOG("BOOT", "DS18B20 found %d sensor(s) on the bus", waterSensor.getDeviceCount());

    drawStatus("Starting...");
    connectWiFi();
    syncTime();
    firebaseSignIn();
    fetchActiveSwimmer();
    fetchWeather();
    lastWeatherMs = millis();
    state.lastTickMs = millis();
    LOG("BOOT", "setup complete, entering main loop in MENU state");
#if SIMULATE
    LOG("SIM", "SIMULATE on - auto-starting a demo session (no sensors/buttons needed)");
    startSession();
#endif
}

void loop()
{
    uint32_t now = millis();

    processButtons();
    tick();

#if SIMULATE
    // Auto-cycle demo sessions: run for SIM_SESSION_MS, save, then start a fresh one.
    if (state.appState == RUNNING && state.totalMs >= SIM_SESSION_MS)
    {
        LOG("SIM", "demo session reached %lus, auto-saving and restarting", (unsigned long)(SIM_SESSION_MS / 1000));
        stopSession();
        startSession();
    }
#endif

    if (state.appState == RUNNING)
    {
        if (now - state.lastSampleMs >= SAMPLE_INTERVAL_MS)
        {
            state.lastSampleMs = now;
            readWaterTemp();
            onSample();
            if (now - lastWeatherMs >= WEATHER_REFRESH_MS)
            {
                fetchWeather();
                lastWeatherMs = now;
            }
            drawSessionPage();
            uploadLive();
        }
    }
    else if (state.appState == PAUSED)
    {
        drawSessionPage();
    }
    else // MENU
    {
        if (now - lastActivePollMs >= ACTIVE_POLL_MS)
        {
            lastActivePollMs = now;
            fetchActiveSwimmer();
        }
        static uint32_t lastHeartbeatMs = 0;
        if (now - lastHeartbeatMs >= 15000UL)
        {
            lastHeartbeatMs = now;
            LOG("MENU", "idle | swimmer='%s' style=%s wifi=%s heap=%u",
                activeSwimmerName.length() ? activeSwimmerName.c_str() : "(none)",
                swimStyles[config.styleIndex],
                WiFi.status() == WL_CONNECTED ? "ok" : "DOWN",
                (unsigned)ESP.getFreeHeap());
        }
        drawMenu();
    }

    delay(40);
}
