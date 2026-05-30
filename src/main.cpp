#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <HX711.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <time.h>
#include "firebase_config.h"

#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_ADDRESS 0x3C

#define HX711_DOUT 19
#define HX711_SCK 18
#define I2C_SDA 21
#define I2C_SCL 22

#define BTN_UP 32
#define BTN_DOWN 33
#define BTN_SELECT 25
#define LED_STATUS 2

#define SAMPLE_INTERVAL_MS 2000
#define FORCE_THRESHOLD_N 8.0f
#define REST_THRESHOLD_MS 3000
#define STROKE_DEBOUNCE_MS 450

HX711 scale;
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
WiFiClientSecure secureClient;

static const char *swimStyles[] = {"Freestyle", "Backstroke", "Breaststroke", "Butterfly", "Kickboard"};
static const char *goalTypes[] = {"Distance", "Time", "Calories"};

struct SessionConfig
{
    uint8_t styleIndex = 0;
    uint8_t goalType = 0;
    float goalValue = 500.0f;
    float strokeLengthCm = 120.0f;
};

struct SessionState
{
    bool running = false;
    uint32_t sessionStartMs = 0;
    uint32_t lastSampleMs = 0;
    uint32_t lastStrokeMs = 0;
    uint32_t lastActiveMs = 0;
    uint32_t totalRestMs = 0;
    uint16_t strokeCount = 0;
    float totalDistanceM = 0.0f;
    float totalWorkJ = 0.0f;
    bool strokeActive = false;
};

SessionConfig config;
SessionState state;

String idToken;
String localId;

bool menuVisible = true;
uint8_t menuIndex = 0;
int8_t editDelta = 0;

bool buttonUpPressed = false;
bool buttonDownPressed = false;
bool buttonSelectPressed = false;

void drawHeader(const String &title)
{
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(0, 0);
    display.println(title);
    display.drawLine(0, 10, SCREEN_WIDTH, 10, SSD1306_WHITE);
}

void drawMenu()
{
    drawHeader("Swim Effort Logger");
    display.setCursor(0, 14);
    display.printf("%s Style: %s\n", menuIndex == 0 ? ">" : " ", swimStyles[config.styleIndex]);
    display.printf("%s Goal: %s\n", menuIndex == 1 ? ">" : " ", goalTypes[config.goalType]);
    display.printf("%s Goal val: %.0f\n", menuIndex == 2 ? ">" : " ", config.goalValue);
    display.printf("%s Stroke len: %.0f cm\n", menuIndex == 3 ? ">" : " ", config.strokeLengthCm);
    if (menuIndex == 4)
    {
        display.setCursor(0, 52);
        display.print("> Start session");
    }
    else
    {
        display.setCursor(0, 52);
        display.print("Press SELECT to continue");
    }
    display.display();
}

void drawSession(float forceN, float powerW)
{
    drawHeader("Session Running");
    display.setCursor(0, 14);
    display.printf("Style: %s\n", swimStyles[config.styleIndex]);
    display.printf("Force: %.2f N\n", forceN);
    display.printf("Power: %.1f W\n", powerW);
    display.printf("Dist: %.2f m\n", state.totalDistanceM);
    display.printf("Strokes: %u\n", state.strokeCount);
    display.display();
}

void drawStatus(const String &message)
{
    drawHeader("Status");
    display.setCursor(0, 24);
    display.println(message);
    display.display();
}

void connectWiFi()
{
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    drawStatus("Connecting Wi-Fi...");
    while (WiFi.status() != WL_CONNECTED)
    {
        delay(500);
        digitalWrite(LED_STATUS, !digitalRead(LED_STATUS));
    }
    digitalWrite(LED_STATUS, HIGH);
    drawStatus("Wi-Fi connected");
    delay(800);
}

void syncTime()
{
    configTime(NTP_TIMEZONE_OFFSET, NTP_DAYLIGHT_OFFSET, "pool.ntp.org", "time.google.com");
    drawStatus("Syncing time...");
    struct tm timeinfo;
    if (!getLocalTime(&timeinfo, 5000))
    {
        drawStatus("NTP sync failed");
        delay(1000);
        return;
    }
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

    int httpCode = http.POST(payload);
    if (httpCode != HTTP_CODE_OK)
    {
        drawStatus("Firebase sign-in failed");
        http.end();
        return false;
    }

    String response = http.getString();
    StaticJsonDocument<512> doc;
    deserializeJson(doc, response);
    idToken = doc["idToken"].as<String>();
    localId = doc["localId"].as<String>();
    http.end();

    if (idToken.length() == 0 || localId.length() == 0)
    {
        drawStatus("Invalid Firebase auth");
        return false;
    }

    drawStatus("Firebase signed in");
    delay(500);
    return true;
}

String firestorePayload(float forceN, float powerW, float distanceM, uint16_t strokes, uint32_t restMs)
{
    String ts = getIsoTimestamp();
    String payload = "{\"fields\":{";
    payload += "\"timestamp\":{\"timestampValue\":\"" + ts + "\"},";
    payload += "\"force\":{\"doubleValue\": " + String(forceN, 3) + "},";
    payload += "\"power\":{\"doubleValue\": " + String(powerW, 3) + "},";
    payload += "\"distance\":{\"doubleValue\": " + String(distanceM, 3) + "},";
    payload += "\"strokeCount\":{\"integerValue\": " + String(strokes) + "},";
    payload += "\"restMs\":{\"integerValue\": " + String(restMs) + "},";
    payload += "\"swimStyle\":{\"stringValue\":\"" + String(swimStyles[config.styleIndex]) + "\"},";
    payload += "\"goalType\":{\"stringValue\":\"" + String(goalTypes[config.goalType]) + "\"},";
    payload += "\"goalValue\":{\"doubleValue\": " + String(config.goalValue, 1) + "}";
    payload += "}}";
    return payload;
}

bool uploadSessionPoint(float forceN, float powerW, float distanceM, uint16_t strokes, uint32_t restMs)
{
    if (idToken.length() == 0 || localId.length() == 0)
    {
        if (!firebaseSignIn())
        {
            return false;
        }
    }

    secureClient.setInsecure();
    HTTPClient http;
    String endpoint = String("https://firestore.googleapis.com/v1/projects/") + FIREBASE_PROJECT_ID + "/databases/(default)/documents/users/" + localId + "/sessions";
    http.begin(secureClient, endpoint);
    http.addHeader("Content-Type", "application/json");
    http.addHeader("Authorization", "Bearer " + idToken);

    String payload = firestorePayload(forceN, powerW, distanceM, strokes, restMs);
    int httpCode = http.POST(payload);
    String response = http.getString();
    http.end();

    if (httpCode == HTTP_CODE_OK || httpCode == HTTP_CODE_CREATED)
    {
        return true;
    }

    Serial.printf("Firestore upload failed: %d %s\n", httpCode, response.c_str());
    return false;
}

void updateSession(float forceN, float dtSeconds)
{
    bool active = forceN > FORCE_THRESHOLD_N;
    float strokeLengthM = config.strokeLengthCm / 100.0f;
    float sampleWork = 0.0f;

    if (active && !state.strokeActive && (millis() - state.lastStrokeMs) > STROKE_DEBOUNCE_MS)
    {
        state.strokeActive = true;
        state.strokeCount++;
        state.totalDistanceM += strokeLengthM;
        sampleWork += forceN * strokeLengthM;
        state.lastStrokeMs = millis();
        state.lastActiveMs = millis();
    }

    if (!active && state.strokeActive)
    {
        state.strokeActive = false;
    }

    if (millis() - state.lastActiveMs > REST_THRESHOLD_MS)
    {
        state.totalRestMs += uint32_t(dtSeconds * 1000);
    }

    state.totalWorkJ += sampleWork;
}

void processButtons()
{
    bool currentUp = digitalRead(BTN_UP) == LOW;
    bool currentDown = digitalRead(BTN_DOWN) == LOW;
    bool currentSelect = digitalRead(BTN_SELECT) == LOW;

    if (currentUp && !buttonUpPressed)
    {
        buttonUpPressed = true;
        if (!state.running)
        {
            if (menuIndex == 0)
                config.styleIndex = (config.styleIndex + 4) % 5;
            else if (menuIndex == 1)
                config.goalType = (config.goalType + 2) % 3;
            else if (menuIndex == 2)
                config.goalValue = max(0.0f, config.goalValue - 50.0f);
            else if (menuIndex == 3)
                config.strokeLengthCm = max(50.0f, config.strokeLengthCm - 5.0f);
        }
    }
    else if (!currentUp)
    {
        buttonUpPressed = false;
    }

    if (currentDown && !buttonDownPressed)
    {
        buttonDownPressed = true;
        if (!state.running)
        {
            if (menuIndex == 0)
                config.styleIndex = (config.styleIndex + 1) % 5;
            else if (menuIndex == 1)
                config.goalType = (config.goalType + 1) % 3;
            else if (menuIndex == 2)
                config.goalValue += 50.0f;
            else if (menuIndex == 3)
                config.strokeLengthCm += 5.0f;
        }
    }
    else if (!currentDown)
    {
        buttonDownPressed = false;
    }

    if (currentSelect && !buttonSelectPressed)
    {
        buttonSelectPressed = true;
        if (!state.running)
        {
            if (menuIndex < 4)
            {
                menuIndex = (menuIndex + 1) % 5;
            }
            else
            {
                state.running = true;
                uint32_t now = millis();
                state.sessionStartMs = now;
                state.lastSampleMs = now;
                state.lastActiveMs = now;
                state.lastStrokeMs = 0;
                state.totalDistanceM = 0.0f;
                state.totalRestMs = 0;
                state.strokeCount = 0;
                state.totalWorkJ = 0.0f;
                drawStatus("Session started");
                delay(500);
            }
        }
        else
        {
            state.running = false;
            drawStatus("Session stopped");
            delay(500);
            menuVisible = true;
        }
    }
    else if (!currentSelect)
    {
        buttonSelectPressed = false;
    }
}

void setup()
{
    pinMode(BTN_UP, INPUT_PULLUP);
    pinMode(BTN_DOWN, INPUT_PULLUP);
    pinMode(BTN_SELECT, INPUT_PULLUP);
    pinMode(LED_STATUS, OUTPUT);

    Serial.begin(115200);
    delay(100);
    Wire.begin(I2C_SDA, I2C_SCL);
    if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS))
    {
        Serial.println("SSD1306 allocation failed");
        while (true)
            ;
    }
    display.clearDisplay();
    display.display();

    scale.begin(HX711_DOUT, HX711_SCK);
    scale.set_scale(2280.f);
    scale.tare();

    drawStatus("Starting...");
    connectWiFi();
    syncTime();
    firebaseSignIn();
}

void loop()
{
    processButtons();

    if (state.running)
    {
        uint32_t now = millis();
        if (now - state.lastSampleMs >= SAMPLE_INTERVAL_MS)
        {
            state.lastSampleMs = now;
            float forceKg = scale.get_units(5);
            float forceN = forceKg * 9.80665f;
            float intervalSeconds = SAMPLE_INTERVAL_MS / 1000.0f;
            updateSession(forceN, intervalSeconds);
            float elapsedSeconds = max(1.0f, (now - state.sessionStartMs) / 1000.0f);
            float powerW = state.totalWorkJ / elapsedSeconds;
            drawSession(forceN, powerW);
            uploadSessionPoint(forceN, powerW, state.totalDistanceM, state.strokeCount, state.totalRestMs);
        }
    }
    else
    {
        if (menuVisible)
        {
            drawMenu();
        }
    }

    delay(50);
}
