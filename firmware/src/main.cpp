/*
  DCB118 charger BLE monitor
  Board: Seeed Studio XIAO ESP32C3

  BLE publishes one status byte for the GitHub Pages app.
  D1/GPIO3 and D2/GPIO4 read the inverted NPN level shifters:
    CTL HIGH -> GPIO LOW  -> LED on
    CTL LOW  -> GPIO HIGH -> LED off
  OTA updates use the board's Wi-Fi access point.

  Status byte:
    0 standby
    1 charging          Stage 1: large blink, small off
                        Stage 2: large solid, small blink or off
    2 fully charged     both segments solid
    3 temperature delay large blink, yellow/small on
    4 fault

  Serial commands at 115200:
    help
    status
    cal
    ota
*/

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <BLE2902.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>

static const char *DEVICE_NAME = "DCB118";
static const char *SERVICE_UUID = "7e110001-6e63-4dcb-9d38-666571120000";
static const char *STATUS_UUID = "7e110002-6e63-4dcb-9d38-666571120000";

static const char *OTA_SSID = "DCB118-OTA";
static const char *OTA_PASSWORD = "dcb118ota";
static const char *OTA_HOSTNAME = "dcb118";

static const int PIN_LARGE = D1;  // GPIO3, LED201 / large Stage 1 segment
static const int PIN_SMALL = D2;  // GPIO4, LED202 / small Stage 2 segment

static const uint32_t SAMPLE_MS = 50;
static const size_t WINDOW = 40;  // 2.0 s of history
static const uint8_t STATUS_IDLE = 0;
static const uint8_t STATUS_CHARGING = 1;
static const uint8_t STATUS_COMPLETE = 2;
static const uint8_t STATUS_TEMP = 3;
static const uint8_t STATUS_FAULT = 4;

enum LedMode { LED_OFF, LED_ON, LED_BLINK };

BLECharacteristic *statusCharacteristic = nullptr;
WebServer server(80);
bool clientConnected = false;
uint8_t statusByte = STATUS_IDLE;
uint8_t largeSamples[WINDOW];
uint8_t smallSamples[WINDOW];
size_t sampleIndex = 0;
size_t sampleCount = 0;
uint32_t lastSampleMs = 0;
String serialLine;

class ServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer *server) override {
    clientConnected = true;
    Serial.println("BLE client connected");
  }

  void onDisconnect(BLEServer *server) override {
    clientConnected = false;
    Serial.println("BLE client disconnected");
    server->getAdvertising()->start();
  }
};

// NPN collector is open when CTL is low or floating, so the 10k pull-up
// makes GPIO HIGH mean the charger LED is off.
static bool gpioMeansLedOn(int level) { return level == LOW; }

static uint8_t readLedOn(int pin) {
  return gpioMeansLedOn(digitalRead(pin)) ? 1 : 0;
}

static LedMode classify(const uint8_t *samples, size_t count) {
  if (count < WINDOW) {
    return LED_OFF;
  }

  size_t onCount = 0;
  size_t transitions = 0;
  bool prev = samples[0] != 0;
  if (prev) {
    onCount++;
  }

  for (size_t i = 1; i < count; i++) {
    const bool on = samples[i] != 0;
    if (on) {
      onCount++;
    }
    if (on != prev) {
      transitions++;
      prev = on;
    }
  }

  const float onRatio = static_cast<float>(onCount) / static_cast<float>(count);
  if (transitions >= 2 && onRatio > 0.15f && onRatio < 0.85f) {
    return LED_BLINK;
  }
  if (onRatio >= 0.80f) {
    return LED_ON;
  }
  return LED_OFF;
}

static const char *modeName(LedMode mode) {
  switch (mode) {
    case LED_ON:
      return "on";
    case LED_BLINK:
      return "blink";
    default:
      return "off";
  }
}

static const char *statusName(uint8_t status) {
  switch (status) {
    case STATUS_CHARGING:
      return "charging";
    case STATUS_COMPLETE:
      return "fully charged";
    case STATUS_TEMP:
      return "temperature delay";
    case STATUS_FAULT:
      return "fault";
    default:
      return "standby";
  }
}

static uint8_t statusFromLeds(LedMode large, LedMode small) {
  if (large == LED_OFF && small == LED_OFF) {
    return STATUS_IDLE;
  }
  if (large == LED_BLINK && small == LED_OFF) {
    return STATUS_CHARGING;  // Stage 1
  }
  if (large == LED_ON && (small == LED_BLINK || small == LED_OFF)) {
    return STATUS_CHARGING;  // Stage 2, or Stage 1 just finished
  }
  if (large == LED_ON && small == LED_ON) {
    return STATUS_COMPLETE;
  }
  if (large == LED_BLINK && small == LED_ON) {
    return STATUS_TEMP;
  }
  return STATUS_FAULT;
}

static void orderedSamples(const uint8_t *src, uint8_t *dst) {
  for (size_t i = 0; i < WINDOW; i++) {
    dst[i] = src[(sampleIndex + i) % WINDOW];
  }
}

static LedMode currentLarge() {
  uint8_t ordered[WINDOW];
  orderedSamples(largeSamples, ordered);
  return classify(ordered, sampleCount);
}

static LedMode currentSmall() {
  uint8_t ordered[WINDOW];
  orderedSamples(smallSamples, ordered);
  return classify(ordered, sampleCount);
}

static void publishStatus(uint8_t next) {
  if (next == statusByte && statusCharacteristic != nullptr) {
    return;
  }
  statusByte = next;
  if (statusCharacteristic == nullptr) {
    return;
  }
  statusCharacteristic->setValue(&statusByte, 1);
  if (clientConnected) {
    statusCharacteristic->notify();
  }
  Serial.printf("status %u (%s)\n", statusByte, statusName(statusByte));
}

static void printHelp() {
  Serial.println("commands: help, status, cal, ota");
}

static void printOtaInfo() {
  Serial.printf("OTA SSID=%s password=%s url=http://%s/\n",
                OTA_SSID,
                OTA_PASSWORD,
                WiFi.softAPIP().toString().c_str());
}

static void printStatus() {
  Serial.printf("status=%u (%s) large=%s small=%s gpio l=%d s=%d led l=%u s=%u\n",
                statusByte,
                statusName(statusByte),
                modeName(currentLarge()),
                modeName(currentSmall()),
                digitalRead(PIN_LARGE),
                digitalRead(PIN_SMALL),
                readLedOn(PIN_LARGE),
                readLedOn(PIN_SMALL));
}

static void handleCommand(String line) {
  line.trim();
  line.toLowerCase();
  if (line.isEmpty()) {
    return;
  }
  if (line == "help") {
    printHelp();
    return;
  }
  if (line == "status") {
    printStatus();
    return;
  }
  if (line == "ota") {
    printOtaInfo();
    return;
  }
  if (line == "cal") {
    Serial.printf("gpio large=%d small=%d  led_on large=%u small=%u\n",
                  digitalRead(PIN_LARGE),
                  digitalRead(PIN_SMALL),
                  readLedOn(PIN_LARGE),
                  readLedOn(PIN_SMALL));
    return;
  }
  Serial.println("unknown command");
  printHelp();
}

static void pollSerial() {
  while (Serial.available() > 0) {
    const char c = static_cast<char>(Serial.read());
    if (c == '\r') {
      continue;
    }
    if (c == '\n') {
      handleCommand(serialLine);
      serialLine = "";
      continue;
    }
    if (serialLine.length() < 80) {
      serialLine += c;
    }
  }
}

static String htmlPage() {
  String page;
  page.reserve(1600);
  page += F("<!doctype html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>");
  page += F("<title>DCB118 OTA</title><style>body{font:16px sans-serif;max-width:420px;margin:24px auto;padding:0 16px}");
  page += F("button,input{font:inherit;margin:4px 0} .card{border:1px solid #ccc;border-radius:12px;padding:16px;margin:16px 0}</style></head><body>");
  page += F("<h1>DCB118</h1><div class='card'><p>Status: <b>");
  page += String(statusByte);
  page += F(" ");
  page += statusName(statusByte);
  page += F("</b></p><p>Large segment: ");
  page += modeName(currentLarge());
  page += F(" (GPIO ");
  page += String(digitalRead(PIN_LARGE));
  page += F(")</p><p>Small segment: ");
  page += modeName(currentSmall());
  page += F(" (GPIO ");
  page += String(digitalRead(PIN_SMALL));
  page += F(")</p><p>GPIO HIGH means the charger LED is off.</p></div>");
  page += F("<div class='card'><h2>OTA update</h2><form method='POST' action='/update' enctype='multipart/form-data' ");
  page += F("onsubmit=\"this.action='/update?password='+encodeURIComponent(this.password.value)\">");
  page += F("<p><input type='password' name='password' placeholder='OTA password'></p>");
  page += F("<p><input type='file' name='firmware' accept='.bin'></p>");
  page += F("<p><button type='submit'>Upload firmware</button></p></form>");
  page += F("<p>Use firmware.bin from PlatformIO.</p></div></body></html>");
  return page;
}

static bool otaPasswordOk() {
  return server.hasArg("password") && server.arg("password") == OTA_PASSWORD;
}

static void startOta() {
  WiFi.mode(WIFI_AP);
  WiFi.setSleep(false);
  WiFi.softAP(OTA_SSID, OTA_PASSWORD);
  ArduinoOTA.setHostname(OTA_HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.begin();

  server.on("/", HTTP_GET, []() { server.send(200, "text/html", htmlPage()); });
  server.on("/status", HTTP_GET, []() {
    String body = "{\"status\":";
    body += String(statusByte);
    body += ",\"name\":\"";
    body += statusName(statusByte);
    body += "\",\"large\":\"";
    body += modeName(currentLarge());
    body += "\",\"small\":\"";
    body += modeName(currentSmall());
    body += "\",\"large_gpio\":";
    body += String(digitalRead(PIN_LARGE));
    body += ",\"small_gpio\":";
    body += String(digitalRead(PIN_SMALL));
    body += "}";
    server.send(200, "application/json", body);
  });
  server.on(
      "/update", HTTP_POST,
      []() {
        server.sendHeader("Connection", "close");
        if (!otaPasswordOk()) {
          server.send(403, "text/plain", "Bad OTA password");
          return;
        }
        server.send(200, "text/plain", Update.hasError() ? "OTA failed" : "OTA ok, rebooting");
        delay(400);
        ESP.restart();
      },
      []() {
        HTTPUpload &upload = server.upload();
        if (upload.status == UPLOAD_FILE_START) {
          if (!otaPasswordOk()) {
            Update.abort();
            return;
          }
          Serial.printf("OTA start %s\n", upload.filename.c_str());
          if (!Update.begin(UPDATE_SIZE_UNKNOWN)) {
            Update.printError(Serial);
          }
        } else if (upload.status == UPLOAD_FILE_WRITE) {
          if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
            Update.printError(Serial);
          }
        } else if (upload.status == UPLOAD_FILE_END) {
          if (Update.end(true)) {
            Serial.printf("OTA success %u bytes\n", upload.totalSize);
          } else {
            Update.printError(Serial);
          }
        }
      });
  server.begin();
  printOtaInfo();
}

static void startBle() {
  BLEDevice::init(DEVICE_NAME);
  BLEServer *bleServer = BLEDevice::createServer();
  bleServer->setCallbacks(new ServerCallbacks());

  BLEService *service = bleServer->createService(SERVICE_UUID);
  statusCharacteristic = service->createCharacteristic(
      STATUS_UUID,
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  statusCharacteristic->addDescriptor(new BLE2902());
  statusCharacteristic->setValue(&statusByte, 1);
  service->start();

  BLEAdvertising *advertising = BLEDevice::getAdvertising();
  advertising->addServiceUUID(SERVICE_UUID);
  advertising->setScanResponse(true);
  advertising->setMinPreferred(0x06);
  advertising->setMaxPreferred(0x12);
  BLEDevice::startAdvertising();
  Serial.println("BLE advertising as DCB118");
}

void setup() {
  Serial.begin(115200);
  delay(200);

  pinMode(PIN_LARGE, INPUT);
  pinMode(PIN_SMALL, INPUT);

  startBle();
  startOta();
  printHelp();
  Serial.println("Reading D1/D2. GPIO LOW means the charger LED is on.");
}

void loop() {
  pollSerial();
  ArduinoOTA.handle();
  server.handleClient();

  const uint32_t now = millis();
  if (now - lastSampleMs < SAMPLE_MS) {
    return;
  }
  lastSampleMs = now;

  largeSamples[sampleIndex] = readLedOn(PIN_LARGE);
  smallSamples[sampleIndex] = readLedOn(PIN_SMALL);
  sampleIndex = (sampleIndex + 1) % WINDOW;
  if (sampleCount < WINDOW) {
    sampleCount++;
  }

  if (sampleCount < WINDOW) {
    return;
  }

  publishStatus(statusFromLeds(currentLarge(), currentSmall()));
}
