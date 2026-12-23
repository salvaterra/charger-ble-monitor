/*
  DCB118 charger BLE monitor
  Board: Seeed Studio XIAO ESP32C3

  The charger has no data port. This firmware watches the red and yellow
  status LEDs and publishes one byte over BLE for the GitHub Pages app.

  Default wiring uses two phototransistors or LDRs aimed at the LEDs.
  Keep the XIAO electrically isolated from the charger mains side.

    3V3 -- sensor -- D1 (red LED)    -- 10k -- GND
    3V3 -- sensor -- D2 (yellow LED) -- 10k -- GND

  More light raises the ADC reading. If a sensor is wired the other way,
  set LED_ON_IS_HIGH to false.

  Status byte:
    0 idle
    1 charging          red blink, yellow off
    2 charge complete   red solid, yellow off
    3 temperature delay red blink, yellow on
    4 fault             any other LED pattern

  Serial commands at 115200:
    help
    status
    cal
    thresh <0-4095>
    sim <0-4>
    auto
*/

#include <Arduino.h>
#include <BLE2902.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>

static const char *DEVICE_NAME = "DCB118";
static const char *SERVICE_UUID = "7e110001-6e63-4dcb-9d38-666571120000";
static const char *STATUS_UUID = "7e110002-6e63-4dcb-9d38-666571120000";

static const int PIN_RED = D1;     // GPIO3, ADC1
static const int PIN_YELLOW = D2;  // GPIO4, ADC1

static const bool LED_ON_IS_HIGH = true;
static const uint32_t SAMPLE_MS = 50;
static const size_t WINDOW = 40;  // 2.0 s of history
static const uint8_t STATUS_IDLE = 0;
static const uint8_t STATUS_CHARGING = 1;
static const uint8_t STATUS_COMPLETE = 2;
static const uint8_t STATUS_TEMP = 3;
static const uint8_t STATUS_FAULT = 4;

enum LedMode { LED_OFF, LED_ON, LED_BLINK };

BLECharacteristic *statusCharacteristic = nullptr;
bool clientConnected = false;
bool simulate = false;
uint8_t statusByte = STATUS_IDLE;
uint16_t threshold = 1800;
uint16_t redSamples[WINDOW];
uint16_t yellowSamples[WINDOW];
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

static uint16_t readLed(int pin) {
  uint32_t sum = 0;
  for (int i = 0; i < 4; i++) {
    sum += analogRead(pin);
  }
  return static_cast<uint16_t>(sum / 4);
}

static bool sampleIsOn(uint16_t value) {
  const bool high = value >= threshold;
  return LED_ON_IS_HIGH ? high : !high;
}

static LedMode classify(const uint16_t *samples, size_t count) {
  if (count < WINDOW) {
    return LED_OFF;
  }

  size_t onCount = 0;
  size_t transitions = 0;
  bool prev = sampleIsOn(samples[0]);
  if (prev) {
    onCount++;
  }

  for (size_t i = 1; i < count; i++) {
    const bool on = sampleIsOn(samples[i]);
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
      return "complete";
    case STATUS_TEMP:
      return "temperature delay";
    case STATUS_FAULT:
      return "fault";
    default:
      return "idle";
  }
}

static uint8_t statusFromLeds(LedMode red, LedMode yellow) {
  if (red == LED_OFF && yellow == LED_OFF) {
    return STATUS_IDLE;
  }
  if (red == LED_BLINK && yellow == LED_OFF) {
    return STATUS_CHARGING;
  }
  if (red == LED_ON && yellow == LED_OFF) {
    return STATUS_COMPLETE;
  }
  if (red == LED_BLINK && yellow == LED_ON) {
    return STATUS_TEMP;
  }
  return STATUS_FAULT;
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
  Serial.println("commands: help, status, cal, thresh <0-4095>, sim <0-4>, auto");
}

static void printStatus() {
  const LedMode red = classify(redSamples, sampleCount);
  const LedMode yellow = classify(yellowSamples, sampleCount);
  Serial.printf("mode=%s status=%u (%s) red=%s yellow=%s thresh=%u raw r=%u y=%u\n",
                simulate ? "sim" : "auto",
                statusByte,
                statusName(statusByte),
                modeName(red),
                modeName(yellow),
                threshold,
                readLed(PIN_RED),
                readLed(PIN_YELLOW));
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
  if (line == "cal") {
    Serial.printf("raw red=%u yellow=%u thresh=%u on_is_high=%s\n",
                  readLed(PIN_RED),
                  readLed(PIN_YELLOW),
                  threshold,
                  LED_ON_IS_HIGH ? "true" : "false");
    return;
  }
  if (line == "auto") {
    simulate = false;
    Serial.println("sensor mode");
    return;
  }
  if (line.startsWith("thresh ")) {
    const int value = line.substring(7).toInt();
    if (value < 0 || value > 4095) {
      Serial.println("thresh must be 0-4095");
      return;
    }
    threshold = static_cast<uint16_t>(value);
    Serial.printf("threshold %u\n", threshold);
    return;
  }
  if (line.startsWith("sim ")) {
    const int value = line.substring(4).toInt();
    if (value < 0 || value > 4) {
      Serial.println("sim must be 0-4");
      return;
    }
    simulate = true;
    publishStatus(static_cast<uint8_t>(value));
    Serial.printf("simulate %d\n", value);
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

static void startBle() {
  BLEDevice::init(DEVICE_NAME);
  BLEServer *server = BLEDevice::createServer();
  server->setCallbacks(new ServerCallbacks());

  BLEService *service = server->createService(SERVICE_UUID);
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

  analogReadResolution(12);
  analogSetPinAttenuation(PIN_RED, ADC_11db);
  analogSetPinAttenuation(PIN_YELLOW, ADC_11db);
  pinMode(PIN_RED, INPUT);
  pinMode(PIN_YELLOW, INPUT);

  startBle();
  printHelp();
  Serial.println("Aim sensors at the DCB118 red and yellow LEDs.");
}

void loop() {
  pollSerial();

  const uint32_t now = millis();
  if (now - lastSampleMs < SAMPLE_MS) {
    return;
  }
  lastSampleMs = now;

  redSamples[sampleIndex] = readLed(PIN_RED);
  yellowSamples[sampleIndex] = readLed(PIN_YELLOW);
  sampleIndex = (sampleIndex + 1) % WINDOW;
  if (sampleCount < WINDOW) {
    sampleCount++;
  }

  if (simulate || sampleCount < WINDOW) {
    return;
  }

  uint16_t orderedRed[WINDOW];
  uint16_t orderedYellow[WINDOW];
  for (size_t i = 0; i < WINDOW; i++) {
    const size_t src = (sampleIndex + i) % WINDOW;
    orderedRed[i] = redSamples[src];
    orderedYellow[i] = yellowSamples[src];
  }

  publishStatus(statusFromLeds(classify(orderedRed, WINDOW),
                               classify(orderedYellow, WINDOW)));
}
