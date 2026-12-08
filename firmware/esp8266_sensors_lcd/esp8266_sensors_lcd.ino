/**
 * ============================================================================
 * IoT-Based Detection of Pesticide in Organic Fruits and Vegetables
 * ESP8266 Firmware: MQ-135 (A0) + MQ-2 (Digital HIGH/LOW) + 16x2 LCD + Buzzer
 * ============================================================================
 *
 * Required Board in Arduino IDE:
 * - Board: "NodeMCU 1.0 (ESP-12E Module)" or "LOLIN(WEMOS) D1 R2 & mini"
 * - No external Arduino libraries required!
 *
 * Wiring:
 * - MQ-135 AOUT -> 4.7k / 10k Voltage Divider -> A0
 * - MQ-2   D0   -> D0 (GPIO 16) Digital Input
 * - LCD SDA/SCL -> D2 (GPIO 4) / D1 (GPIO 5)
 * - Buzzer (+)  -> D5 (GPIO 14), Alert LED (+) -> D6 (GPIO 12), Button -> D7 (GPIO 13)
 * ============================================================================
 */

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <Wire.h>

#include "config.h"

// Web server instance
ESP8266WebServer server(ESP8266_HTTP_PORT);

bool lcdAvailable = false;
uint8_t lcdAddr = 0x27;

const uint8_t LCD_BACKLIGHT_BIT = 0x08;
const uint8_t LCD_EN_BIT        = 0x04;
const uint8_t LCD_RS_BIT        = 0x01;

// Live sensor state & button state
float lastMq135Mv = 0.0f;
float lastMq2Mv = MQ2_SAFE_MV;
int lastMq2Digital = HIGH;
bool lastMq2Alert = false;
unsigned long lastSampleMs = 0;

bool buttonTriggered = false;
int prevButtonState = HIGH;
unsigned long lastButtonDebounceMs = 0;

// Keep verdict visible on LCD for 8 seconds before returning to live sensor view
unsigned long lastVerdictMs = 0;

// Forward Declarations
bool initLCD();
void lcdShow(const String &line1, const String &line2);
void scanI2CBus();
void sampleSensors(float &mq2_mv, float &mq135_mv, int &mq2_raw_state, bool &mq2_alert);
void warmupSensors();
void connectWiFi();
void triggerActuators(const String &status);
void beepTone(int frequency, int duration_ms);
void handleRoot();
void handleSensors();
void handleVerdict();


void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n========================================================");
  Serial.println("   ESP8266 MQ135(A0) + MQ2(D0) + LCD Node (AgriShield)");
  Serial.println("========================================================");

  pinMode(MQ2_DIGITAL_PIN, INPUT);
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(LED_ALERT_PIN, OUTPUT);
  pinMode(BUTTON_TRIGGER_PIN, INPUT_PULLUP);
  digitalWrite(BUZZER_PIN, LOW);
  digitalWrite(LED_ALERT_PIN, LOW);

  // 1. Initialize I2C on D2 (GPIO4 = SDA) & D1 (GPIO5 = SCL)
  Serial.printf("[*] Initializing I2C LCD (SDA=GPIO%d/D2, SCL=GPIO%d/D1)...\n", I2C_SDA_PIN, I2C_SCL_PIN);
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);

  // 2. Initialize 16x2 I2C LCD
  if (initLCD()) {
    Serial.printf("[+] I2C LCD initialized at 0x%02X.\n", lcdAddr);
    lcdShow("AgriShield ESP82", "Initializing...");
  } else {
    Serial.println("[!] WARNING: No I2C LCD found at 0x27/0x3F.");
    scanI2CBus();
  }

  // 3. Warm up MQ sensor coils
  warmupSensors();

  // 4. Connect to Wi-Fi
  connectWiFi();

  // 5. Start HTTP Server
  server.on("/", HTTP_GET, handleRoot);
  server.on("/sensors", HTTP_GET, handleSensors);
  server.on("/verdict", HTTP_ANY, handleVerdict);
  server.onNotFound([]() {
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.send(404, "application/json", "{\"error\":\"Not found\"}");
  });
  server.begin();
  Serial.printf("[+] HTTP API listening on port %d (/sensors, /verdict)\n", ESP8266_HTTP_PORT);

  // Initial reading & display IP on LCD
  sampleSensors(lastMq2Mv, lastMq135Mv, lastMq2Digital, lastMq2Alert);
  if (WiFi.status() == WL_CONNECTED) {
    lcdShow("Ready! ESP8266:", WiFi.localIP().toString());
  } else {
    lcdShow("Offline Mode", "Check WiFi!");
  }
  beepTone(1000, 150);
}


void loop() {
  server.handleClient();

  // Monitor physical push-button (Active LOW on D7/GPIO13)
  int btnState = digitalRead(BUTTON_TRIGGER_PIN);
  if (btnState == LOW && prevButtonState == HIGH && (millis() - lastButtonDebounceMs > 300)) {
    lastButtonDebounceMs = millis();
    buttonTriggered = true;
    Serial.println("[+] Push button pressed -> flagged for dashboard scan!");
    lcdShow("Button Trigger!", "Scanning...");
    beepTone(1200, 80);
  }
  prevButtonState = btnState;

  // Refresh sensor values every 1.5 seconds
  if (millis() - lastSampleMs >= 1500) {
    lastSampleMs = millis();
    sampleSensors(lastMq2Mv, lastMq135Mv, lastMq2Digital, lastMq2Alert);

    if (millis() - lastVerdictMs > 8000) {
      char line1[17];
      char line2[17];
      snprintf(line1, sizeof(line1), "M135:%4d M2:%s",
               (int)lastMq135Mv,
               lastMq2Alert ? "HIGH" : "LOW ");
      if (WiFi.status() == WL_CONNECTED) {
        snprintf(line2, sizeof(line2), "%s", WiFi.localIP().toString().c_str());
      } else {
        snprintf(line2, sizeof(line2), "WiFi Disconnected");
      }
      lcdShow(line1, line2);
    }
  }

  // Reconnect Wi-Fi if dropped
  if (WiFi.status() != WL_CONNECTED) {
    static unsigned long lastRetryMs = 0;
    if (millis() - lastRetryMs > 10000) {
      lastRetryMs = millis();
      connectWiFi();
    }
  }
}


void sampleSensors(float &mq2_mv, float &mq135_mv, int &mq2_raw_state, bool &mq2_alert) {
  // 1. Read MQ-135 Analog on A0 (0..1023 -> 0..3300 mV on NodeMCU/D1 Mini)
  int32_t a0_accum = 0;
  for (int i = 0; i < SENSOR_SAMPLES; i++) {
    a0_accum += analogRead(MQ135_ANALOG_PIN);
    delay(SAMPLE_DELAY_MS);
    yield();
  }
  mq135_mv = ((float)a0_accum / SENSOR_SAMPLES) * (3300.0f / 1023.0f);

  // 2. Read MQ-2 Digital pin (HIGH / LOW)
  mq2_raw_state = digitalRead(MQ2_DIGITAL_PIN);
  mq2_alert = MQ2_ACTIVE_LOW ? (mq2_raw_state == LOW) : (mq2_raw_state == HIGH);
  mq2_mv = mq2_alert ? MQ2_ALERT_MV : MQ2_SAFE_MV;
}


void handleRoot() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  String html = "<html><body style='font-family:sans-serif;background:#0f172a;color:#e2e8f0;padding:24px;'>";
  html += "<h2>AgriShield ESP8266 Sensor &amp; LCD Node</h2>";
  html += "<p><b>IP Address:</b> " + WiFi.localIP().toString() + "</p>";
  html += "<p><b>MQ-135 (A0):</b> " + String(lastMq135Mv, 1) + " mV</p>";
  html += "<p><b>MQ-2 (Digital D0):</b> " + String(lastMq2Digital == HIGH ? "HIGH" : "LOW") +
          " (" + String(lastMq2Alert ? "GAS DETECTED" : "CLEAN") + ")</p>";
  html += "<p><b>LCD:</b> " + String(lcdAvailable ? ("Connected (0x" + String(lcdAddr, HEX) + ")") : "Not detected") + "</p>";
  html += "<p>JSON endpoint: <a style='color:#38bdf8' href='/sensors'>/sensors</a></p>";
  html += "</body></html>";
  server.send(200, "text/html", html);
}


void handleSensors() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Cache-Control", "no-store");

  sampleSensors(lastMq2Mv, lastMq135Mv, lastMq2Digital, lastMq2Alert);
  bool btnFlag = buttonTriggered;
  buttonTriggered = false;

  char lcdHex[8];
  if (lcdAvailable) {
    snprintf(lcdHex, sizeof(lcdHex), "0x%02X", lcdAddr);
  } else {
    snprintf(lcdHex, sizeof(lcdHex), "none");
  }

  String json = "{";
  json += "\"mq2_mv\":" + String(lastMq2Mv, 1) + ",";
  json += "\"mq2_digital\":\"" + String(lastMq2Digital == HIGH ? "HIGH" : "LOW") + "\",";
  json += "\"mq2_alert\":" + String(lastMq2Alert ? "true" : "false") + ",";
  json += "\"mq135_mv\":" + String(lastMq135Mv, 1) + ",";
  json += "\"lcd_addr\":\"" + String(lcdHex) + "\",";
  json += "\"button_triggered\":" + String(btnFlag ? "true" : "false") + ",";
  json += "\"ip\":\"" + WiFi.localIP().toString() + "\"";
  json += "}";

  server.send(200, "application/json", json);
}


void handleVerdict() {
  server.sendHeader("Access-Control-Allow-Origin", "*");

  String status = server.hasArg("status") ? server.arg("status") : "SAFE";
  String risk = server.hasArg("risk") ? server.arg("risk") : "0.0";
  String conf = server.hasArg("conf") ? server.arg("conf") : "100";
  String produce = server.hasArg("produce") ? server.arg("produce") : "Produce";

  status.toUpperCase();
  lastVerdictMs = millis();

  char line1[17];
  char line2[17];
  snprintf(line1, sizeof(line1), "%s: %s", produce.c_str(), status.c_str());
  snprintf(line2, sizeof(line2), "Risk:%s%% C:%s%%", risk.c_str(), conf.c_str());
  lcdShow(line1, line2);

  Serial.printf("[+] Verdict received -> %s | Risk=%s%% | Conf=%s%%\n",
                line1, risk.c_str(), conf.c_str());

  server.send(200, "application/json", "{\"success\":true}");
  triggerActuators(status);
}


void triggerActuators(const String &status) {
  if (status == "UNSAFE") {
    for (int i = 0; i < 4; i++) {
      digitalWrite(LED_ALERT_PIN, HIGH);
      beepTone(1500, 200);
      digitalWrite(LED_ALERT_PIN, LOW);
      delay(150);
    }
  } else if (status == "MODERATE") {
    digitalWrite(LED_ALERT_PIN, HIGH);
    beepTone(900, 400);
    delay(800);
    digitalWrite(LED_ALERT_PIN, LOW);
  } else {
    digitalWrite(LED_ALERT_PIN, LOW);
    beepTone(600, 100);
    delay(100);
    beepTone(800, 150);
  }
}


void beepTone(int frequency, int duration_ms) {
  tone(BUZZER_PIN, frequency);
  delay(duration_ms);
  noTone(BUZZER_PIN);
  digitalWrite(BUZZER_PIN, LOW);
}


void warmupSensors() {
  Serial.printf("[*] Sensor warm-up (%d seconds)...\n", QUICK_WARMUP_SEC);
  for (int s = QUICK_WARMUP_SEC; s > 0; s--) {
    char line1[17];
    snprintf(line1, sizeof(line1), "MQ Warmup: %2ds", s);
    lcdShow(line1, "Heating Coils...");
    digitalWrite(LED_ALERT_PIN, (s % 2 == 0) ? HIGH : LOW);
    delay(1000);
    yield();
  }
  digitalWrite(LED_ALERT_PIN, LOW);
  Serial.println("[+] Sensors warmed up.");
}


void connectWiFi() {
  Serial.printf("[*] Connecting to WiFi '%s'...", WIFI_SSID);
  lcdShow("Connecting WiFi", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - start < WIFI_TIMEOUT_MS)) {
    delay(400);
    Serial.print(".");
    yield();
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\n[+] WiFi Connected!");
    Serial.printf("    ESP8266 IP Address: %s\n", WiFi.localIP().toString().c_str());
    lcdShow("ESP8266 IP:", WiFi.localIP().toString());
  } else {
    Serial.println("\n[!] WiFi connection timed out.");
    lcdShow("WiFi Timeout!", "Check SSID/Pass");
  }
}


void scanI2CBus() {
  Serial.print("    I2C devices found:");
  int count = 0;
  for (uint8_t addr = 0x08; addr <= 0x77; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      Serial.printf(" 0x%02X", addr);
      count++;
    }
  }
  if (count == 0) Serial.print(" NONE");
  Serial.println();
  Serial.println("    Check LCD VCC=5V, GND=GND, SDA=D2(GPIO4), SCL=D1(GPIO5).");
}


// ----------------------------------------------------------------------------
// Built-in PCF8574 I2C 16x2 LCD Driver (no external LCD library required)
// ----------------------------------------------------------------------------
void lcdWriteExpander(uint8_t data) {
  Wire.beginTransmission(lcdAddr);
  Wire.write(data | LCD_BACKLIGHT_BIT);
  Wire.endTransmission();
}

void lcdPulseEnable(uint8_t data) {
  lcdWriteExpander(data | LCD_EN_BIT);
  delayMicroseconds(2);
  lcdWriteExpander(data & ~LCD_EN_BIT);
  delayMicroseconds(50);
}

void lcdWrite4Bits(uint8_t nibble) {
  lcdWriteExpander(nibble);
  lcdPulseEnable(nibble);
}

void lcdSend(uint8_t value, uint8_t mode) {
  uint8_t highNib = (value & 0xF0) | mode;
  uint8_t lowNib  = ((value << 4) & 0xF0) | mode;
  lcdWrite4Bits(highNib);
  lcdWrite4Bits(lowNib);
}

void lcdCommand(uint8_t cmd) {
  lcdSend(cmd, 0x00);
}

void lcdSetCursor(uint8_t col, uint8_t row) {
  const uint8_t row_offsets[] = {0x00, 0x40, 0x14, 0x54};
  if (row >= LCD_ROWS) row = LCD_ROWS - 1;
  lcdCommand(0x80 | (col + row_offsets[row]));
}

void lcdShow(const String &line1, const String &line2) {
  if (!lcdAvailable) return;
  String lines[2] = {line1, line2};
  for (int r = 0; r < 2 && r < LCD_ROWS; r++) {
    lcdSetCursor(0, r);
    for (int c = 0; c < LCD_COLS; c++) {
      char ch = (c < (int)lines[r].length()) ? lines[r][c] : ' ';
      lcdSend((uint8_t)ch, LCD_RS_BIT);
    }
  }
}

bool initLCD() {
  uint8_t foundAddr = 0;
  if (LCD_I2C_ADDR != 0x00) {
    Wire.beginTransmission(LCD_I2C_ADDR);
    if (Wire.endTransmission() == 0) {
      foundAddr = LCD_I2C_ADDR;
    }
  } else {
    const uint8_t candidates[] = {0x27, 0x3F, 0x26, 0x20, 0x38};
    for (size_t i = 0; i < sizeof(candidates); i++) {
      Wire.beginTransmission(candidates[i]);
      if (Wire.endTransmission() == 0) {
        foundAddr = candidates[i];
        break;
      }
    }
  }

  if (foundAddr == 0) {
    lcdAvailable = false;
    return false;
  }

  lcdAddr = foundAddr;
  lcdAvailable = true;

  delay(50);
  lcdWriteExpander(0x00);
  delay(10);

  lcdWrite4Bits(0x30);
  delay(5);
  lcdWrite4Bits(0x30);
  delay(1);
  lcdWrite4Bits(0x30);
  delay(1);
  lcdWrite4Bits(0x20);
  delay(1);

  lcdCommand(0x28);
  lcdCommand(0x0C);
  lcdCommand(0x01);
  delay(3);
  lcdCommand(0x06);

  return true;
}
