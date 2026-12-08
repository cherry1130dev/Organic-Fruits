/**
 * ============================================================================
 * IoT-Based Detection of Pesticide in Organic Fruits and Vegetables
 * Firmware for ESP32-CAM (AI-Thinker) + ADS1115 + MQ-2 + MQ-135
 * ============================================================================
 *
 * Required Libraries (Install via Arduino IDE Library Manager):
 * 1. "Adafruit ADS1X15" by Adafruit (v2.4.0+)
 * 2. "ArduinoJson" by Benoit Blanchon (v6.21.0+)
 * 3. ESP32 Board Package by Espressif Systems (v2.0.11+)
 *
 * Board Settings in Arduino IDE:
 * - Board: "AI Thinker ESP32-CAM"
 * - CPU Frequency: 240MHz (WiFi/BT)
 * - Flash Frequency: 80MHz
 * - Flash Mode: QIO
 * - Partition Scheme: "Huge APP (3MB No OTA/1MB SPIFFS)"
 * - Core Debug Level: None / Info
 * - PSRAM: Enabled
 * ============================================================================
 */

#include "esp_camera.h"
#include "img_converters.h"
#include <WiFi.h>
#include <Wire.h>
#include <Adafruit_ADS1X15.h>
#include <ArduinoJson.h>
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"

#include "camera_pins.h"
#include "config.h"

// Hardware instances
Adafruit_ADS1115 ads;
WiFiClient client;
WiFiServer streamServer(STREAM_PORT);
SemaphoreHandle_t cameraMutex = NULL;
bool streamTaskStarted = false;

// 16x2 I2C LCD State (PCF8574 backpack: P0=RS, P1=RW, P2=EN, P3=BL, P4..P7=D4..D7)
uint8_t lcdAddr = 0x27;
bool lcdAvailable = false;
const uint8_t LCD_BACKLIGHT_BIT = 0x08;
const uint8_t LCD_EN_BIT        = 0x04;
const uint8_t LCD_RS_BIT        = 0x01;

// Multipart boundary
const char* BOUNDARY = "----ESP32CamPesticideBoundary7MA4YWxkTrZu0gW";

// Function Declarations
bool initLCD();
void lcdShow(const String &line1, const String &line2);
bool initCamera();
void connectWiFi();
void registerESP32Stream();
void startStreamServer();
void streamServerTask(void *pvParameters);
bool captureJpegFrame(camera_fb_t **out_fb, uint8_t **out_buf, size_t *out_len, bool *out_alloc, uint8_t sw_quality, int *out_w, int *out_h);
void releaseJpegFrame(camera_fb_t *fb, uint8_t *jpg_buf, bool alloc_jpg);
void warmupSensors();
void sampleSensors(float &mq2_mv, float &mq135_mv);
bool sendInspectionPayload(float mq2_mv, float mq135_mv, const String &produce);
void triggerActuators(const String &status, float risk_score);
void beep(int frequency, int duration_ms);


void setup() {
  // Disable brownout detector to prevent reboot on WiFi transmit current spikes
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);

  Serial.begin(115200);
  delay(1000);
  Serial.println("\n========================================================");
  Serial.println("   IoT Organic Produce Pesticide Detection System");
  Serial.println("   Firmware: ESP32-CAM + ADS1115 + LCD + MQ2 + MQ135");
  Serial.println("========================================================");

  // Initialize GPIO Actuators
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(LED_ALERT_PIN, OUTPUT);
  pinMode(BUTTON_TRIGGER_PIN, INPUT_PULLUP);
  digitalWrite(BUZZER_PIN, LOW);
  digitalWrite(LED_ALERT_PIN, LOW);

  // 1. Initialize I2C Bus on GPIO14 (SDA) and GPIO15 (SCL)
  // This solves the ESP32-CAM ADC2 conflict with WiFi!
  Serial.printf("[*] Initializing I2C (SDA=GPIO%d, SCL=GPIO%d)...\n", I2C_SDA_PIN, I2C_SCL_PIN);
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);

  // 1b. Initialize 16x2 I2C LCD (auto-detects 0x27 / 0x3F)
  if (initLCD()) {
    Serial.printf("[+] I2C LCD initialized at 0x%02X.\n", lcdAddr);
    lcdShow("AgriShield IoT", "Initializing...");
  } else {
    Serial.println("[!] WARNING: No I2C LCD found at 0x27/0x3F. Check SDA/SCL/5V.");
  }

  // 2. Initialize ADS1115 ADC
  Serial.println("[*] Connecting to ADS1115 16-bit ADC...");
  if (!ads.begin(ADS1115_I2C_ADDR, &Wire)) {
    Serial.println("[!] ERROR: ADS1115 not found at 0x48! Check wiring.");
    lcdShow("ADS1115 Error!", "Check 0x48 Wire");
    // Blink LED error code
    while (1) {
      digitalWrite(LED_ALERT_PIN, HIGH);
      delay(200);
      digitalWrite(LED_ALERT_PIN, LOW);
      delay(200);
    }
  }
  // GAIN_ONE: +/- 4.096V 1 bit = 0.125mV (ideal for 3.3V or scaled 5V inputs)
  ads.setGain(GAIN_ONE);
  Serial.println("[+] ADS1115 initialized successfully.");

  // 3. Initialize Camera Sensor
  cameraMutex = xSemaphoreCreateMutex();
  Serial.println("[*] Initializing Camera Sensor...");
  lcdShow("Init Camera...", "Please wait");
  if (!initCamera()) {
    Serial.println("[!] ERROR: Camera initialization failed!");
    lcdShow("Camera Error!", "Check Ribbon/PSU");
    while (1) { delay(1000); }
  }
  Serial.println("[+] Camera initialized successfully.");

  // 4. Sensor Warm-up Countdown
  warmupSensors();

  // 5. Connect to WiFi Network & Start Live MJPEG Stream Server
  connectWiFi();
  startStreamServer();

  Serial.println("\n[+] Setup complete. System ready for produce screening.");
  lcdShow("System Ready!", WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : "Offline Mode");
  beep(1000, 150); // Ready chime
}


void loop() {
  // Check trigger condition
  bool shouldTrigger = false;

  if (OPERATION_MODE == MODE_BUTTON) {
    Serial.println("[*] Waiting for push button press to inspect produce...");
    lcdShow("Press Button to", String("Scan: ") + TARGET_PRODUCE);
    while (digitalRead(BUTTON_TRIGGER_PIN) == HIGH) {
      delay(50);
    }
    Serial.println("[+] Button pressed! Starting inspection...");
    shouldTrigger = true;
    delay(300); // Debounce
  } else {
    // Timer Trigger Mode
    shouldTrigger = true;
  }

  if (shouldTrigger) {
    // Ensure WiFi is connected
    if (WiFi.status() != WL_CONNECTED) {
      connectWiFi();
    }

    // Step 1: Read and average MQ-2 and MQ-135 sensors via ADS1115
    float mq2_mv = 0.0, mq135_mv = 0.0;
    lcdShow(String("Scan: ") + TARGET_PRODUCE, "Reading Sensors");
    sampleSensors(mq2_mv, mq135_mv);

    // Step 2: Capture JPEG photo and POST to Flask ML server
    Serial.println("[*] Capturing image and sending payload to backend...");
    char sensorLine[17];
    snprintf(sensorLine, sizeof(sensorLine), "M2:%d M135:%d", (int)mq2_mv, (int)mq135_mv);
    lcdShow(sensorLine, "Uploading ML...");
    bool success = sendInspectionPayload(mq2_mv, mq135_mv, TARGET_PRODUCE);

    if (!success) {
      Serial.println("[!] Retrying transmission in 3 seconds...");
      lcdShow("Server Retry...", SERVER_HOST);
      delay(3000);
      success = sendInspectionPayload(mq2_mv, mq135_mv, TARGET_PRODUCE);
      if (!success) {
        lcdShow("Upload Failed!", SERVER_HOST);
      }
    }

    // Step 3: Handle cycle delay or deep sleep
    if (ENABLE_DEEP_SLEEP) {
      Serial.printf("[*] Entering Deep Sleep for %d seconds...\n", SLEEP_DURATION_SEC);
      esp_sleep_enable_timer_wakeup((uint64_t)SLEEP_DURATION_SEC * 1000000ULL);
      esp_deep_sleep_start();
    } else {
      Serial.printf("[*] Sleeping for %d seconds until next scan...\n\n", TIMER_INTERVAL_SEC);
      delay(TIMER_INTERVAL_SEC * 1000);
    }
  }
}


/**
 * Take multiple samples from ADS1115 and compute average millivolts
 */
void sampleSensors(float &mq2_mv, float &mq135_mv) {
  int32_t mq2_accum = 0;
  int32_t mq135_accum = 0;

  Serial.printf("[*] Sampling sensors (%d samples averaged)...\n", SENSOR_SAMPLES);
  for (int i = 0; i < SENSOR_SAMPLES; i++) {
    int16_t raw_mq2 = ads.readADC_SingleEnded(ADS_CH_MQ2);
    int16_t raw_mq135 = ads.readADC_SingleEnded(ADS_CH_MQ135);
    
    mq2_accum += raw_mq2;
    mq135_accum += raw_mq135;
    delay(SAMPLE_DELAY_MS);
  }

  float avg_raw_mq2 = (float)mq2_accum / SENSOR_SAMPLES;
  float avg_raw_mq135 = (float)mq135_accum / SENSOR_SAMPLES;

  // Convert raw 16-bit counts to millivolts (GAIN_ONE: 0.125 mV per LSB)
  mq2_mv = avg_raw_mq2 * 0.125f;
  mq135_mv = avg_raw_mq135 * 0.125f;

  Serial.printf("[+] MQ-2 (A0):   %.1f mV (Raw: %.0f)\n", mq2_mv, avg_raw_mq2);
  Serial.printf("[+] MQ-135 (A1): %.1f mV (Raw: %.0f)\n", mq135_mv, avg_raw_mq135);
}


/**
 * Capture camera frame and send multipart/form-data POST request
 */
bool sendInspectionPayload(float mq2_mv, float mq135_mv, const String &produce) {
  // Connect to Laptop Flask Server first so camera mutex is never held during TCP connect
  Serial.printf("[*] Connecting to http://%s:%d%s...\n", SERVER_HOST, SERVER_PORT, ANALYZE_ENDPOINT);
  if (!client.connect(SERVER_HOST, SERVER_PORT)) {
    Serial.println("[!] Failed to connect to Flask server!");
    return false;
  }

  // Capture JPEG picture safely under camera mutex
  camera_fb_t *fb = NULL;
  uint8_t *jpg_buf = NULL;
  size_t jpg_len = 0;
  int img_width = 0;
  int img_height = 0;
  bool allocated_jpg = false;

  if (!captureJpegFrame(&fb, &jpg_buf, &jpg_len, &allocated_jpg, 80, &img_width, &img_height)) {
    Serial.println("[!] Camera capture/JPEG conversion failed!");
    client.stop();
    return false;
  }

  Serial.printf("[+] JPEG captured: %u bytes (%dx%d)\n", (unsigned int)jpg_len, img_width, img_height);

  // Build form fields
  String part_mq2 = String("--") + BOUNDARY + "\r\n" +
                    "Content-Disposition: form-data; name=\"mq2_raw\"\r\n\r\n" +
                    String(mq2_mv, 1) + "\r\n";

  String part_mq135 = String("--") + BOUNDARY + "\r\n" +
                      "Content-Disposition: form-data; name=\"mq135_raw\"\r\n\r\n" +
                      String(mq135_mv, 1) + "\r\n";

  String part_produce = String("--") + BOUNDARY + "\r\n" +
                        "Content-Disposition: form-data; name=\"produce_type\"\r\n\r\n" +
                        produce + "\r\n";

  String part_ip = String("--") + BOUNDARY + "\r\n" +
                   "Content-Disposition: form-data; name=\"esp32_ip\"\r\n\r\n" +
                   WiFi.localIP().toString() + "\r\n";

  String part_port = String("--") + BOUNDARY + "\r\n" +
                     "Content-Disposition: form-data; name=\"stream_port\"\r\n\r\n" +
                     String(STREAM_PORT) + "\r\n";

  String file_header = String("--") + BOUNDARY + "\r\n" +
                       "Content-Disposition: form-data; name=\"image\"; filename=\"esp32_scan.jpg\"\r\n" +
                       "Content-Type: image/jpeg\r\n\r\n";

  String footer = String("\r\n--") + BOUNDARY + "--\r\n";

  // Calculate total payload length
  size_t total_length = part_mq2.length() + part_mq135.length() + part_produce.length() +
                        part_ip.length() + part_port.length() +
                        file_header.length() + jpg_len + footer.length();

  // Send HTTP POST headers (HTTP/1.0 avoids chunked encoding on Flask response)
  client.printf("POST %s HTTP/1.0\r\n", ANALYZE_ENDPOINT);
  client.printf("Host: %s:%d\r\n", SERVER_HOST, SERVER_PORT);
  client.println("User-Agent: ESP32-CAM-Pesticide-Screen/1.0");
  client.println("Connection: close");
  client.printf("Content-Type: multipart/form-data; boundary=%s\r\n", BOUNDARY);
  client.printf("Content-Length: %u\r\n\r\n", (unsigned int)total_length);

  // Send body parts
  client.print(part_mq2);
  client.print(part_mq135);
  client.print(part_produce);
  client.print(part_ip);
  client.print(part_port);
  client.print(file_header);

  // Stream raw image buffer in 1024-byte chunks
  size_t bytes_remaining = jpg_len;
  uint8_t *fb_ptr = jpg_buf;
  while (bytes_remaining > 0) {
    size_t chunk_size = (bytes_remaining < 1024) ? bytes_remaining : 1024;
    client.write(fb_ptr, chunk_size);
    fb_ptr += chunk_size;
    bytes_remaining -= chunk_size;
  }
  client.print(footer);

  // Free JPEG and camera buffers immediately
  releaseJpegFrame(fb, jpg_buf, allocated_jpg);
  fb = NULL;
  jpg_buf = NULL;
  Serial.println("[+] Request sent. Waiting for ML response...");

  // Wait for first response byte
  unsigned long start_time = millis();
  while (!client.available()) {
    if (!client.connected() || (millis() - start_time > HTTP_TIMEOUT_MS)) {
      Serial.println("[!] Server response timeout!");
      client.stop();
      return false;
    }
    delay(10);
  }

  // Read complete HTTP response and locate JSON body
  bool in_body = false;
  String json_body = "";
  while ((client.connected() || client.available()) && (millis() - start_time < HTTP_TIMEOUT_MS)) {
    if (client.available()) {
      String line = client.readStringUntil('\n');
      if (!in_body) {
        if (line == "\r" || line.length() == 0) {
          in_body = true;
        }
      } else {
        json_body += line;
      }
    } else {
      delay(5);
    }
  }
  client.stop();

  Serial.println("\n[+] Raw Server Response:");
  Serial.println(json_body);

  // Parse JSON response
  DynamicJsonDocument doc(3072);
  DeserializationError err = deserializeJson(doc, json_body);
  if (err) {
    Serial.printf("[!] JSON parse error: %s\n", err.c_str());
    return false;
  }

  const char* status = doc["status"] | "UNKNOWN";
  float risk_score = doc["risk_score"] | 0.0;
  float confidence = doc["confidence"] | 0.0;
  const char* recommendation = doc["action_recommendation"] | "";

  Serial.println("========================================================");
  Serial.printf("   VERDICT:       %s\n", status);
  Serial.printf("   RISK SCORE:    %.1f %%\n", risk_score);
  Serial.printf("   CONFIDENCE:    %.1f %%\n", confidence);
  Serial.printf("   ACTION:        %s\n", recommendation);
  Serial.println("========================================================");

  // Update 16x2 I2C LCD with verdict & risk score
  char lcdLine1[17];
  char lcdLine2[17];
  snprintf(lcdLine1, sizeof(lcdLine1), "%s: %s", produce.c_str(), status);
  snprintf(lcdLine2, sizeof(lcdLine2), "Risk:%.1f%% C:%.0f%%", risk_score, confidence);
  lcdShow(lcdLine1, lcdLine2);

  // Actuate local Buzzer + LED
  triggerActuators(String(status), risk_score);
  return true;
}


/**
 * Drive local buzzer and LED indicators based on ML verdict
 */
void triggerActuators(const String &status, float risk_score) {
  if (status == "UNSAFE") {
    Serial.println("[!] ALERT: UNSAFE produce! Actuating alarm buzzer & LED...");
    for (int i = 0; i < 4; i++) {
      digitalWrite(LED_ALERT_PIN, HIGH);
      beep(1500, 200);
      digitalWrite(LED_ALERT_PIN, LOW);
      delay(150);
    }
  } else if (status == "MODERATE") {
    Serial.println("[*] Warning: Moderate residue. Beeping alert...");
    digitalWrite(LED_ALERT_PIN, HIGH);
    beep(900, 400);
    delay(1000);
    digitalWrite(LED_ALERT_PIN, LOW);
  } else {
    // SAFE
    Serial.println("[+] Produce is SAFE. Emitting confirmation chime.");
    digitalWrite(LED_ALERT_PIN, LOW);
    beep(600, 100);
    delay(100);
    beep(800, 150);
  }
}


/**
 * Simple tone generation on piezo buzzer pin
 */
void beep(int frequency, int duration_ms) {
  long half_period = 1000000L / (frequency * 2);
  long cycles = ((long)frequency * duration_ms) / 1000;
  for (long i = 0; i < cycles; i++) {
    digitalWrite(BUZZER_PIN, HIGH);
    delayMicroseconds(half_period);
    digitalWrite(BUZZER_PIN, LOW);
    delayMicroseconds(half_period);
  }
}


/**
 * Warm up MQ sensors to stabilize surface heating element
 */
void warmupSensors() {
  Serial.printf("[*] Sensor heating element warming up (%d seconds)...\n", QUICK_WARMUP_SEC);
  for (int s = QUICK_WARMUP_SEC; s > 0; s--) {
    Serial.printf("    Warmup countdown: %d sec remaining...\r", s);
    char lcdLine[17];
    snprintf(lcdLine, sizeof(lcdLine), "MQ Warmup: %2ds", s);
    lcdShow(lcdLine, "Heating Coils...");
    digitalWrite(LED_ALERT_PIN, (s % 2 == 0) ? HIGH : LOW);
    delay(1000);
  }
  digitalWrite(LED_ALERT_PIN, LOW);
  Serial.println("\n[+] Sensors operational and stabilized.");
}


/**
 * Connect to local WiFi network
 */
void connectWiFi() {
  Serial.printf("[*] Connecting to WiFi SSID: '%s'...", WIFI_SSID);
  lcdShow("Connecting WiFi", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < WIFI_TIMEOUT_MS) {
    delay(400);
    Serial.print(".");
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\n[+] WiFi Connected!");
    Serial.printf("    Local IP Address: %s\n", WiFi.localIP().toString().c_str());
    Serial.printf("    Target Server:    http://%s:%d\n", SERVER_HOST, SERVER_PORT);
    Serial.printf("    ESP32 Stream URL: http://%s:%d/stream\n", WiFi.localIP().toString().c_str(), STREAM_PORT);
    lcdShow("WiFi Connected", WiFi.localIP().toString());
    registerESP32Stream();
  } else {
    Serial.println("\n[!] WiFi connection timed out! Working in offline retry mode.");
    lcdShow("WiFi Timeout!", "Retrying...");
  }
}


/**
 * Notify Flask backend of this ESP32-CAM's IP & stream port on connect
 */
void registerESP32Stream() {
  WiFiClient regClient;
  if (!regClient.connect(SERVER_HOST, SERVER_PORT)) {
    return;
  }
  String payload = String("{\"esp32_ip\":\"") + WiFi.localIP().toString() +
                   String("\",\"stream_port\":") + String(STREAM_PORT) + String("}");
  regClient.printf("POST %s HTTP/1.0\r\n", REGISTER_ENDPOINT);
  regClient.printf("Host: %s:%d\r\n", SERVER_HOST, SERVER_PORT);
  regClient.println("Content-Type: application/json");
  regClient.println("Connection: close");
  regClient.printf("Content-Length: %u\r\n\r\n", (unsigned int)payload.length());
  regClient.print(payload);
  delay(20);
  regClient.stop();
}


/**
 * Thread-safe camera capture helper (supports native JPEG and RHYX-M21-45 RGB565 -> JPEG)
 */
bool captureJpegFrame(camera_fb_t **out_fb, uint8_t **out_buf, size_t *out_len, bool *out_alloc, uint8_t sw_quality, int *out_w, int *out_h) {
  *out_fb = NULL;
  *out_buf = NULL;
  *out_len = 0;
  *out_alloc = false;

  if (cameraMutex != NULL) {
    if (xSemaphoreTake(cameraMutex, pdMS_TO_TICKS(1500)) != pdTRUE) {
      return false;
    }
  }

  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) {
    if (cameraMutex != NULL) xSemaphoreGive(cameraMutex);
    return false;
  }

  if (out_w) *out_w = fb->width;
  if (out_h) *out_h = fb->height;

  if (fb->format == PIXFORMAT_JPEG) {
    *out_fb = fb;
    *out_buf = fb->buf;
    *out_len = fb->len;
    *out_alloc = false;
    return true;
  }

  uint8_t *jpg_buf = NULL;
  size_t jpg_len = 0;
  bool converted = frame2jpg(fb, sw_quality, &jpg_buf, &jpg_len);
  esp_camera_fb_return(fb);
  if (cameraMutex != NULL) xSemaphoreGive(cameraMutex);

  if (!converted || !jpg_buf) {
    if (jpg_buf) free(jpg_buf);
    return false;
  }

  *out_fb = NULL;
  *out_buf = jpg_buf;
  *out_len = jpg_len;
  *out_alloc = true;
  return true;
}

void releaseJpegFrame(camera_fb_t *fb, uint8_t *jpg_buf, bool alloc_jpg) {
  if (alloc_jpg && jpg_buf) {
    free(jpg_buf);
  }
  if (fb) {
    esp_camera_fb_return(fb);
    if (cameraMutex != NULL) xSemaphoreGive(cameraMutex);
  }
}


/**
 * Start background MJPEG live stream HTTP server on STREAM_PORT (port 81)
 */
void startStreamServer() {
  if (streamTaskStarted) return;
  streamServer.begin();
  streamTaskStarted = true;
  xTaskCreatePinnedToCore(streamServerTask, "ESP32StreamTask", 8192, NULL, 1, NULL, 1);
  Serial.printf("[+] Live MJPEG stream server listening on port %d (/stream, /capture)\n", STREAM_PORT);
}


void streamServerTask(void *pvParameters) {
  (void)pvParameters;
  WiFiClient activeStreamClient;
  unsigned long lastFrameMs = 0;

  for (;;) {
    WiFiClient newClient = streamServer.accept();
    if (newClient) {
      String reqLine = "";
      unsigned long reqWaitStart = millis();
      while (newClient.connected() && !newClient.available() && (millis() - reqWaitStart < 1000)) {
        vTaskDelay(pdMS_TO_TICKS(5));
      }
      if (newClient.available()) {
        reqLine = newClient.readStringUntil('\n');
        unsigned long drainStart = millis();
        while (newClient.available() && (millis() - drainStart < 200)) {
          String h = newClient.readStringUntil('\n');
          if (h == "\r" || h.length() == 0) break;
        }
      }

      if (reqLine.indexOf("GET /capture") >= 0) {
        uint8_t *jpg_buf = NULL;
        size_t jpg_len = 0;
        bool alloc_jpg = false;
        camera_fb_t *fb = NULL;
        if (captureJpegFrame(&fb, &jpg_buf, &jpg_len, &alloc_jpg, 75, NULL, NULL)) {
          newClient.println("HTTP/1.1 200 OK");
          newClient.println("Content-Type: image/jpeg");
          newClient.println("Access-Control-Allow-Origin: *");
          newClient.println("Cache-Control: no-store");
          newClient.printf("Content-Length: %u\r\n", (unsigned int)jpg_len);
          newClient.println("Connection: close");
          newClient.println();
          size_t rem = jpg_len;
          uint8_t *ptr = jpg_buf;
          while (rem > 0 && newClient.connected()) {
            size_t chunk = (rem < 1024) ? rem : 1024;
            size_t w = newClient.write(ptr, chunk);
            if (w == 0) break;
            ptr += w;
            rem -= w;
          }
          releaseJpegFrame(fb, jpg_buf, alloc_jpg);
        } else {
          newClient.println("HTTP/1.1 503 Service Unavailable");
          newClient.println("Access-Control-Allow-Origin: *");
          newClient.println("Connection: close\r\n");
        }
        newClient.stop();
      } else if (reqLine.indexOf("GET /stream") >= 0 || reqLine.indexOf("GET / ") >= 0) {
        if (activeStreamClient && activeStreamClient.connected()) {
          activeStreamClient.stop();
        }
        activeStreamClient = newClient;
        activeStreamClient.println("HTTP/1.1 200 OK");
        activeStreamClient.println("Content-Type: multipart/x-mixed-replace; boundary=frame");
        activeStreamClient.println("Access-Control-Allow-Origin: *");
        activeStreamClient.println("Cache-Control: no-store, no-cache, must-revalidate");
        activeStreamClient.println("Connection: close");
        activeStreamClient.println();
      } else {
        newClient.println("HTTP/1.1 404 Not Found");
        newClient.println("Access-Control-Allow-Origin: *");
        newClient.println("Connection: close\r\n");
        newClient.stop();
      }
    }

    if (activeStreamClient && activeStreamClient.connected()) {
      unsigned long now = millis();
      if (now - lastFrameMs >= 80) {
        lastFrameMs = now;
        uint8_t *jpg_buf = NULL;
        size_t jpg_len = 0;
        bool alloc_jpg = false;
        camera_fb_t *fb = NULL;

        if (captureJpegFrame(&fb, &jpg_buf, &jpg_len, &alloc_jpg, 65, NULL, NULL)) {
          activeStreamClient.print("--frame\r\nContent-Type: image/jpeg\r\nContent-Length: ");
          activeStreamClient.print((unsigned int)jpg_len);
          activeStreamClient.print("\r\n\r\n");

          size_t rem = jpg_len;
          uint8_t *ptr = jpg_buf;
          while (rem > 0 && activeStreamClient.connected()) {
            size_t chunk = (rem < 1024) ? rem : 1024;
            size_t w = activeStreamClient.write(ptr, chunk);
            if (w == 0) {
              activeStreamClient.stop();
              break;
            }
            ptr += w;
            rem -= w;
          }
          if (activeStreamClient.connected()) {
            activeStreamClient.print("\r\n");
          }
          releaseJpegFrame(fb, jpg_buf, alloc_jpg);
        }
      }
      vTaskDelay(pdMS_TO_TICKS(15));
    } else {
      if (activeStreamClient) {
        activeStreamClient.stop();
      }
      vTaskDelay(pdMS_TO_TICKS(40));
    }
  }
}


/**
 * Built-in PCF8574 I2C 16x2 LCD Driver (no external LCD library required)
 */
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

  lcdCommand(0x28); // 4-bit, 2 lines, 5x8 font
  lcdCommand(0x0C); // Display ON, cursor OFF
  lcdCommand(0x01); // Clear display
  delay(3);
  lcdCommand(0x06); // Increment cursor

  return true;
}


/**
 * Configure AI-Thinker camera pins and clock (OV2640 JPEG or RHYX-M21-45/GC2145 RGB565)
 */
bool initCamera() {
  camera_config_t config = {};
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;
  config.pin_d0 = Y2_GPIO_NUM;
  config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM;
  config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM;
  config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM;
  config.pin_d7 = Y9_GPIO_NUM;
  config.pin_xclk = XCLK_GPIO_NUM;
  config.pin_pclk = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM;
  config.pin_href = HREF_GPIO_NUM;
  config.pin_sscb_sda = SIOD_GPIO_NUM;
  config.pin_sscb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn = PWDN_GPIO_NUM;
  config.pin_reset = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;
  config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;

  // Frame size & quality
  if (psramFound()) {
    config.frame_size = FRAMESIZE_VGA; // 640x480
    config.jpeg_quality = 12;          // 0-63 (lower is higher quality)
    config.fb_count = 2;
    config.fb_location = CAMERA_FB_IN_PSRAM;
  } else {
    config.frame_size = FRAMESIZE_QVGA; // 320x240
    config.jpeg_quality = 14;
    config.fb_count = 1;
    config.fb_location = CAMERA_FB_IN_DRAM;
  }

  esp_err_t err = esp_camera_init(&config);
  if (err == ESP_ERR_NOT_SUPPORTED) {
    // Sensors like RHYX-M21-45 (GC2145) lack hardware JPEG and output raw pixels;
    // fall back to RGB565 + software frame2jpg() compression.
    Serial.println("[*] Sensor lacks hardware JPEG. Falling back to RGB565 + software JPEG...");
    config.pixel_format = PIXFORMAT_RGB565;
    config.frame_size = FRAMESIZE_QVGA;
    config.fb_count = 1;
    err = esp_camera_init(&config);
  }

  if (err != ESP_OK) {
    Serial.printf("[!] Camera init failed with error 0x%x\n", err);
    return false;
  }

  sensor_t *s = esp_camera_sensor_get();
  if (s != NULL) {
    Serial.printf("[+] Camera sensor PID: 0x%04X\n", s->id.PID);
  }
  return true;
}
