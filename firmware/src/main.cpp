/*
  DCB118 charger BLE monitor
  Board: Seeed Studio XIAO ESP32C3

  BLE publishes one status byte for the GitHub Pages app.
  The charger switches the LED ground side, so CTL is active low.
  D1/GPIO3 (large) and D2/GPIO4 (small) read it through inverting NPN level shifters:
    CTL LOW  -> GPIO HIGH -> LED on
    CTL HIGH -> GPIO LOW  -> LED off
  A disconnected CTL or unpowered charger also reads as LED on.
  The board joins the home Wi-Fi from .env. OTA and the debug page
  use that LAN address, or dcb118.local.

  Status byte:
    0 standby
    1 charging          Stage 1: large blink, small off
                        Stage 2: large solid, small blink or off
    2 fully charged     both segments solid
    3 temperature delay not reported: the yellow LED is not wired, so this
                        looks like Stage 1 charging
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
#include <ESPmDNS.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>

#include "wifi_secrets.h"

static const char *DEVICE_NAME = "DCB118";
static const char *SERVICE_UUID = "7e110001-6e63-4dcb-9d38-666571120000";
static const char *STATUS_UUID = "7e110002-6e63-4dcb-9d38-666571120000";
static const char *DEBUG_UUID = "7e110003-6e63-4dcb-9d38-666571120000";

static const char *OTA_SSID = "DCB118-OTA";
static const char *OTA_PASSWORD = "dcb118ota";
static const char *OTA_HOSTNAME = "dcb118";
static bool wifiStaConnected = false;
static uint32_t lastWifiCheckMs = 0;

static const int PIN_LARGE = D1;  // GPIO3, LED201 / large Stage 1 segment
static const int PIN_SMALL = D2;  // GPIO4, LED202 / small Stage 2 segment

static const uint32_t SAMPLE_MS = 50;
static const size_t WINDOW = 40;  // 2.0 s of history
static const size_t SETTLE = 3;   // 150 ms before a level change counts
static const uint8_t STATUS_IDLE = 0;
static const uint8_t STATUS_CHARGING = 1;
static const uint8_t STATUS_COMPLETE = 2;
static const uint8_t STATUS_TEMP = 3;
static const uint8_t STATUS_FAULT = 4;

enum LedMode { LED_OFF, LED_ON, LED_BLINK };

BLECharacteristic *statusCharacteristic = nullptr;
BLECharacteristic *debugCharacteristic = nullptr;
uint32_t lastDebugMs = 0;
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

// CTL is active low. The NPN is off when CTL is low, so the 10k pull-up
// makes GPIO HIGH mean the charger LED is on. A floating CTL looks the same.
static bool gpioMeansLedOn(int level) { return level == HIGH; }

static uint8_t readLedOn(int pin) {
  return gpioMeansLedOn(digitalRead(pin)) ? 1 : 0;
}

static LedMode classify(const uint8_t *samples, size_t count) {
  if (count < WINDOW) {
    return LED_OFF;
  }

  size_t onCount = 0;
  size_t transitions = 0;
  size_t lastChange = 0;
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
      lastChange = i;
      prev = on;
    }
  }

  // At most one change: report the present level instead of waiting for the
  // window to fill, so a newly solid LED does not read as off.
  if (transitions <= 1) {
    const bool settled = transitions == 0 || count - lastChange >= SETTLE;
    return (settled ? prev : !prev) ? LED_ON : LED_OFF;
  }

  const float onRatio = static_cast<float>(onCount) / static_cast<float>(count);
  if (onRatio > 0.15f && onRatio < 0.85f) {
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
  // Both sensed LEDs are red. Temperature delay lights the yellow LED, which is
  // not wired, so one solid and one blinking red segment is charging.
  if (large == LED_BLINK && small == LED_ON) {
    return STATUS_CHARGING;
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

static const char *levelName(int level) { return level == LOW ? "LOW" : "HIGH"; }

static String debugText() {
  String body;
  body.reserve(160);
  body += F("D1=");
  body += levelName(digitalRead(PIN_LARGE));
  body += F(" D2=");
  body += levelName(digitalRead(PIN_SMALL));
  body += F(" large=");
  body += modeName(currentLarge());
  body += F(" small=");
  body += modeName(currentSmall());
  body += F(" status=");
  body += String(statusByte);
  body += F(" ");
  body += statusName(statusByte);
  return body;
}

static void publishDebug() {
  if (debugCharacteristic == nullptr) {
    return;
  }
  const String body = debugText();
  debugCharacteristic->setValue(body.c_str());
  if (clientConnected) {
    debugCharacteristic->notify();
  }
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

static IPAddress wifiAddress() {
  return wifiStaConnected ? WiFi.localIP() : WiFi.softAPIP();
}

static void printOtaInfo() {
  Serial.printf("OTA host=%s.local ip=%s password=%s url=http://%s/\n",
                OTA_HOSTNAME,
                wifiAddress().toString().c_str(),
                OTA_PASSWORD,
                wifiAddress().toString().c_str());
}

static void startMdns() {
  if (!MDNS.begin(OTA_HOSTNAME)) {
    Serial.println("mDNS start failed");
    return;
  }
  MDNS.addService("http", "tcp", 80);
  MDNS.addService("arduino", "tcp", 3232);
}

static bool connectHomeWifi() {
  WiFi.mode(WIFI_STA);
  // ESP-IDF aborts if Wi-Fi modem sleep is off while Bluetooth is on.
  WiFi.setSleep(true);
  WiFi.setHostname(OTA_HOSTNAME);
  WiFi.begin(HOME_SSID, HOME_PASSWORD);
  Serial.printf("Joining Wi-Fi %s\n", HOME_SSID);

  const uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    delay(250);
  }

  wifiStaConnected = WiFi.status() == WL_CONNECTED;
  if (wifiStaConnected) {
    Serial.printf("Wi-Fi connected ip=%s\n", WiFi.localIP().toString().c_str());
    startMdns();
    return true;
  }

  Serial.println("Home Wi-Fi failed, starting recovery AP");
  WiFi.mode(WIFI_AP);
  WiFi.softAP(OTA_SSID, OTA_PASSWORD);
  return false;
}

static void pollWifi() {
  if (!wifiStaConnected) {
    return;
  }
  const uint32_t now = millis();
  if (now - lastWifiCheckMs < 5000) {
    return;
  }
  lastWifiCheckMs = now;
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Wi-Fi lost, reconnecting");
    WiFi.disconnect();
    WiFi.begin(HOME_SSID, HOME_PASSWORD);
  }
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

static String historyBits(const uint8_t *samples) {
  String bits;
  bits.reserve(WINDOW);
  if (sampleCount < WINDOW) {
    for (size_t i = 0; i < sampleCount; i++) {
      bits += samples[i] ? '1' : '0';
    }
    return bits;
  }
  for (size_t i = 0; i < WINDOW; i++) {
    bits += samples[(sampleIndex + i) % WINDOW] ? '1' : '0';
  }
  return bits;
}

static String debugJson() {
  String body;
  body.reserve(360);
  body += F("{\"ms\":");
  body += String(millis());
  body += F(",\"status\":");
  body += String(statusByte);
  body += F(",\"name\":\"");
  body += statusName(statusByte);
  body += F("\",\"large\":\"");
  body += modeName(currentLarge());
  body += F("\",\"small\":\"");
  body += modeName(currentSmall());
  body += F("\",\"large_gpio\":");
  body += String(digitalRead(PIN_LARGE));
  body += F(",\"small_gpio\":");
  body += String(digitalRead(PIN_SMALL));
  body += F(",\"large_on\":");
  body += String(readLedOn(PIN_LARGE));
  body += F(",\"small_on\":");
  body += String(readLedOn(PIN_SMALL));
  body += F(",\"large_hist\":\"");
  body += historyBits(largeSamples);
  body += F("\",\"small_hist\":\"");
  body += historyBits(smallSamples);
  body += F("\"}");
  return body;
}

static String htmlPage() {
  String page;
  page.reserve(2800);
  page += F("<!doctype html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>");
  page += F("<title>DCB118 debug</title><style>body{font:16px sans-serif;max-width:520px;margin:24px auto;padding:0 16px}");
  page += F("button,input{font:inherit;margin:4px 0} .card{border:1px solid #ccc;border-radius:12px;padding:16px;margin:16px 0}");
  page += F("code{font-size:13px;word-break:break-all} .on{color:#0a0} .off{color:#666}</style></head><body>");
  page += F("<h1>DCB118 live debug</h1><div class='card'>");
  page += F("<p>Status: <b id='status'>...</b></p>");
  page += F("<p>Large D1/GPIO3: <b id='large'>...</b> pin <span id='large_gpio'>?</span> LED <span id='large_on'>?</span></p>");
  page += F("<p>Small D2/GPIO4: <b id='small'>...</b> pin <span id='small_gpio'>?</span> LED <span id='small_on'>?</span></p>");
  page += F("<p>Pin HIGH means the charger LED is on. Pin LOW means it is off.</p>");
  page += F("<p>Large hist 1=on<br><code id='large_hist'></code></p>");
  page += F("<p>Small hist 1=on<br><code id='small_hist'></code></p>");
  page += F("<p>Updated <span id='ms'>0</span> ms</p></div>");
  page += F("<div class='card'><h2>OTA update</h2><form method='POST' action='/update' enctype='multipart/form-data' ");
  page += F("onsubmit=\"this.action='/update?password='+encodeURIComponent(this.password.value)\">");
  page += F("<p><input type='password' name='password' placeholder='OTA password'></p>");
  page += F("<p><input type='file' name='firmware' accept='.bin'></p>");
  page += F("<p><button type='submit'>Upload firmware</button></p></form></div>");
  page += F("<script>const $=id=>document.getElementById(id);async function tick(){try{const j=await(await fetch('/debug',{cache:'no-store'})).json();");
  page += F("$('status').textContent=j.status+' '+j.name;$('large').textContent=j.large;$('small').textContent=j.small;");
  page += F("$('large_gpio').textContent=j.large_gpio?'HIGH':'LOW';$('small_gpio').textContent=j.small_gpio?'HIGH':'LOW';");
  page += F("$('large_on').textContent=j.large_on?'on':'off';$('small_on').textContent=j.small_on?'on':'off';");
  page += F("$('large_hist').textContent=j.large_hist;$('small_hist').textContent=j.small_hist;$('ms').textContent=j.ms;");
  page += F("}catch(e){$('status').textContent='read failed';}}setInterval(tick,200);tick();</script>");
  page += F("</body></html>");
  return page;
}

static bool otaPasswordOk() {
  return server.hasArg("password") && server.arg("password") == OTA_PASSWORD;
}

static void startOta() {
  connectHomeWifi();
  ArduinoOTA.setHostname(OTA_HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.begin();

  server.on("/", HTTP_GET, []() { server.send(200, "text/html", htmlPage()); });
  server.on("/live", HTTP_GET, []() { server.send(200, "text/html", htmlPage()); });
  server.on("/debug", HTTP_GET, []() { server.send(200, "application/json", debugJson()); });
  server.on("/status", HTTP_GET, []() { server.send(200, "application/json", debugJson()); });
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
  BLEDevice::setMTU(185);
  BLEServer *bleServer = BLEDevice::createServer();
  bleServer->setCallbacks(new ServerCallbacks());

  BLEService *service = bleServer->createService(SERVICE_UUID);
  statusCharacteristic = service->createCharacteristic(
      STATUS_UUID,
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  statusCharacteristic->addDescriptor(new BLE2902());
  statusCharacteristic->setValue(&statusByte, 1);
  debugCharacteristic = service->createCharacteristic(
      DEBUG_UUID,
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  debugCharacteristic->addDescriptor(new BLE2902());
  debugCharacteristic->setValue("D1=? D2=?");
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
  Serial.println("Reading D1/D2. GPIO HIGH means the charger LED is on.");
}

void loop() {
  pollSerial();
  pollWifi();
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

  if (sampleCount >= WINDOW) {
    publishStatus(statusFromLeds(currentLarge(), currentSmall()));
  }

  if (now - lastDebugMs >= 200) {
    lastDebugMs = now;
    publishDebug();
  }
}
