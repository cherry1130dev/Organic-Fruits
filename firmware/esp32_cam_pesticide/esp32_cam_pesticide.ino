/**
 * ============================================================================
 * IoT-Based Detection of Pesticide in Organic Fruits and Vegetables
 * ESP32-CAM Firmware: Dedicated Live Video Stream (/stream) & Snapshot (/capture)
 * ============================================================================
 *
 * Board Settings in Arduino IDE:
 * - Board: "AI Thinker ESP32-CAM"
 * - CPU Frequency: 240MHz (WiFi/BT)
 * - Flash Frequency: 80MHz
 * - Flash Mode: QIO
 * - Partition Scheme: "Huge APP (3MB No OTA/1MB SPIFFS)"
 * - PSRAM: Enabled (recommended for 320x240 / 640x480; auto-falls back to 160x120 if disabled)
 *
 * No external libraries required (uses built-in ESP32 WiFi + esp_camera)!
 * Supports both OV2640 (hardware JPEG) and RHYX-M21-45 / GC2145 (RGB565 -> software JPEG).
 * ============================================================================
 */

#include "esp_camera.h"
#include "img_converters.h"
#include <WiFi.h>
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"

#include "camera_pins.h"
#include "config.h"

WiFiServer streamServer(STREAM_PORT);
WiFiClient activeStreamClient;
unsigned long lastFrameMs = 0;

// Pre-allocated small JPEG output buffer for frame2jpg_cb() (avoids to_jpg's 64KB+ malloc)
#define SW_JPG_PSRAM_SIZE 32768
#define SW_JPG_DRAM_SIZE  16384
uint8_t *swJpgBuf = NULL;
size_t swJpgCap = 0;

struct SmallJpgCtx {
  uint8_t *buf;
  size_t capacity;
  size_t len;
  bool overflow;
};

size_t smallJpgCallback(void *arg, size_t index, const void *data, size_t len) {
  SmallJpgCtx *ctx = (SmallJpgCtx *)arg;
  if (!ctx || !ctx->buf) return 0;
  if (index == 0) ctx->len = 0;
  if (ctx->len + len > ctx->capacity) {
    ctx->overflow = true;
    return 0;
  }
  memcpy(ctx->buf + ctx->len, data, len);
  ctx->len += len;
  return len;
}

bool initCamera();
void connectWiFi();
bool captureJpegFrame(camera_fb_t **out_fb, uint8_t **out_buf, size_t *out_len, bool *out_alloc, uint8_t sw_quality);
void releaseJpegFrame(camera_fb_t *fb, uint8_t *jpg_buf, bool alloc_jpg);


void setup() {
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);

  Serial.begin(115200);
  delay(800);
  Serial.println("\n========================================================");
  Serial.println("   ESP32-CAM Live Video Stream Node (AgriShield IoT)");
  Serial.println("========================================================");

  Serial.println("[*] Initializing Camera Sensor...");
  if (!initCamera()) {
    Serial.println("[!] ERROR: Camera initialization failed!");
    while (1) { delay(1000); }
  }
  Serial.println("[+] Camera initialized successfully.");

  // Pre-allocate compact JPEG buffer BEFORE WiFi fragments DRAM
  sensor_t *s = esp_camera_sensor_get();
  if (s != NULL && s->pixformat != PIXFORMAT_JPEG) {
    if (psramFound()) {
      swJpgBuf = (uint8_t *)ps_malloc(SW_JPG_PSRAM_SIZE);
      if (swJpgBuf) swJpgCap = SW_JPG_PSRAM_SIZE;
    }
    if (!swJpgBuf) {
      swJpgBuf = (uint8_t *)malloc(SW_JPG_DRAM_SIZE);
      if (swJpgBuf) swJpgCap = SW_JPG_DRAM_SIZE;
    }
    if (!swJpgBuf) {
      swJpgBuf = (uint8_t *)malloc(12288);
      if (swJpgBuf) swJpgCap = 12288;
    }
    Serial.printf("[*] Software JPEG buffer: %u bytes (Free heap: %u bytes)\n",
                  (unsigned int)swJpgCap, (unsigned int)ESP.getFreeHeap());
  }

  connectWiFi();
  streamServer.begin();
  Serial.printf("[+] Stream Server ready on port %d (/stream, /capture)\n", STREAM_PORT);
}


void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    static unsigned long lastRetryMs = 0;
    if (millis() - lastRetryMs > 10000) {
      lastRetryMs = millis();
      connectWiFi();
    }
    delay(50);
    return;
  }

  // Handle incoming HTTP requests (/stream, /capture, /)
  WiFiClient newClient = streamServer.accept();
  if (newClient) {
    String reqLine = "";
    unsigned long reqWaitStart = millis();
    while (newClient.connected() && !newClient.available() && (millis() - reqWaitStart < 1000)) {
      delay(5);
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
      camera_fb_t *fb = NULL;
      uint8_t *jpg_buf = NULL;
      size_t jpg_len = 0;
      bool alloc_jpg = false;

      if (captureJpegFrame(&fb, &jpg_buf, &jpg_len, &alloc_jpg, 80)) {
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
    } else if (reqLine.indexOf("GET /stream") >= 0) {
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
    } else if (reqLine.indexOf("GET / ") >= 0) {
      String html = "<html><body style='font-family:sans-serif;background:#0f172a;color:#e2e8f0;padding:24px;'>";
      html += "<h2>AgriShield ESP32-CAM Stream Node</h2>";
      html += "<p><b>IP Address:</b> " + WiFi.localIP().toString() + "</p>";
      html += "<p><img src='/stream' style='max-width:100%;border-radius:8px;border:1px solid #334155;'></p>";
      html += "</body></html>";
      newClient.println("HTTP/1.1 200 OK");
      newClient.println("Content-Type: text/html");
      newClient.println("Access-Control-Allow-Origin: *");
      newClient.printf("Content-Length: %u\r\n", (unsigned int)html.length());
      newClient.println("Connection: close\r\n");
      newClient.print(html);
      newClient.stop();
    } else {
      newClient.println("HTTP/1.1 404 Not Found");
      newClient.println("Access-Control-Allow-Origin: *");
      newClient.println("Connection: close\r\n");
      newClient.stop();
    }
  }

  // Send next live MJPEG frame if stream viewer is connected
  if (activeStreamClient && activeStreamClient.connected()) {
    unsigned long now = millis();
    if (now - lastFrameMs >= 80) {
      lastFrameMs = now;
      camera_fb_t *fb = NULL;
      uint8_t *jpg_buf = NULL;
      size_t jpg_len = 0;
      bool alloc_jpg = false;

      if (captureJpegFrame(&fb, &jpg_buf, &jpg_len, &alloc_jpg, 70)) {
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
    delay(10);
  } else {
    if (activeStreamClient) {
      activeStreamClient.stop();
    }
    delay(25);
  }
}


bool captureJpegFrame(camera_fb_t **out_fb, uint8_t **out_buf, size_t *out_len, bool *out_alloc, uint8_t sw_quality) {
  *out_fb = NULL;
  *out_buf = NULL;
  *out_len = 0;
  *out_alloc = false;

  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) return false;

  if (fb->format == PIXFORMAT_JPEG) {
    *out_fb = fb;
    *out_buf = fb->buf;
    *out_len = fb->len;
    *out_alloc = false;
    return true;
  }

  // Use frame2jpg_cb() into the pre-allocated compact buffer so to_jpg.cpp never
  // tries to malloc() a 64KB-128KB temporary JPEG buffer (which fails without PSRAM).
  if (swJpgBuf != NULL && swJpgCap > 0) {
    SmallJpgCtx ctx = { swJpgBuf, swJpgCap, 0, false };
    bool ok = frame2jpg_cb(fb, sw_quality, smallJpgCallback, &ctx);
    if ((!ok || ctx.overflow) && sw_quality > 45) {
      ctx.len = 0;
      ctx.overflow = false;
      ok = frame2jpg_cb(fb, 45, smallJpgCallback, &ctx);
    }
    esp_camera_fb_return(fb);
    if (ok && !ctx.overflow && ctx.len > 0) {
      *out_fb = NULL;
      *out_buf = swJpgBuf;
      *out_len = ctx.len;
      *out_alloc = false; // Pre-allocated shared buffer; keep alive across frames
      return true;
    }
    return false;
  }

  // Fallback only if pre-allocation failed
  uint8_t *jpg_buf = NULL;
  size_t jpg_len = 0;
  bool converted = frame2jpg(fb, sw_quality, &jpg_buf, &jpg_len);
  esp_camera_fb_return(fb);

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
  }
}


void connectWiFi() {
  Serial.printf("[*] Connecting to WiFi '%s'...", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - start < WIFI_TIMEOUT_MS)) {
    delay(400);
    Serial.print(".");
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\n[+] WiFi Connected!");
    Serial.printf("    ESP32-CAM IP:     %s\n", WiFi.localIP().toString().c_str());
    Serial.printf("    Live Stream URL:  http://%s:%d/stream\n", WiFi.localIP().toString().c_str(), STREAM_PORT);
    Serial.printf("    Snapshot URL:     http://%s:%d/capture\n", WiFi.localIP().toString().c_str(), STREAM_PORT);
  } else {
    Serial.println("\n[!] WiFi connection timed out! Will retry...");
  }
}


bool initCamera() {
  bool hasPsram = psramFound();
  Serial.printf("[*] PSRAM: %s\n", hasPsram ? "Found" : "Not found (enable Tools -> PSRAM for 320x240)");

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

  if (hasPsram) {
    config.frame_size = FRAMESIZE_VGA;
    config.jpeg_quality = 12;
    config.fb_count = 2;
    config.fb_location = CAMERA_FB_IN_PSRAM;
  } else {
    config.frame_size = FRAMESIZE_QVGA;
    config.jpeg_quality = 14;
    config.fb_count = 1;
    config.fb_location = CAMERA_FB_IN_DRAM;
  }

  esp_err_t err = esp_camera_init(&config);
  if (err == ESP_ERR_NOT_SUPPORTED) {
    // RHYX-M21-45 / GC2145 raw RGB565 fallback
    Serial.println("[*] Sensor lacks hardware JPEG. Falling back to RGB565 + software JPEG...");
    config.pixel_format = PIXFORMAT_RGB565;
    config.fb_count = 1;
    if (hasPsram) {
      config.frame_size = FRAMESIZE_QVGA;
      config.fb_location = CAMERA_FB_IN_PSRAM;
    } else {
      config.frame_size = FRAMESIZE_QQVGA;
      config.fb_location = CAMERA_FB_IN_DRAM;
    }
    err = esp_camera_init(&config);

    if (err != ESP_OK && hasPsram) {
      Serial.println("[*] Retrying RGB565 at QQVGA (160x120) in DRAM...");
      config.frame_size = FRAMESIZE_QQVGA;
      config.fb_location = CAMERA_FB_IN_DRAM;
      err = esp_camera_init(&config);
    }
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
