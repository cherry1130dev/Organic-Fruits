/**
 * ============================================================================
 * IoT Pesticide Detection - ESP8266 Sensor + LCD + Buzzer Configuration
 * Hardware: NodeMCU / Wemos D1 Mini + MQ-135 (A0) + MQ-2 (D0) + 16x2 I2C LCD
 * ============================================================================
 * No ADS1115 and no laptop IP needed!
 * - MQ-135 AOUT -> Voltage Divider (4.7k / 10k) -> ESP8266 A0
 * - MQ-2   D0   -> ESP8266 D0 (GPIO 16) Digital HIGH/LOW
 * - LCD SDA/SCL -> ESP8266 D2 (GPIO 4) / D1 (GPIO 5)
 * ============================================================================
 */

#ifndef CONFIG_H
#define CONFIG_H

// --- WiFi Settings ---
#define WIFI_SSID         "Easitronics"
#define WIFI_PASSWORD     "123456789"
#define WIFI_TIMEOUT_MS   20000

// --- HTTP Server Port ---
#define ESP8266_HTTP_PORT 80

// --- I2C Pins for 16x2 I2C LCD ---
// NodeMCU / Wemos D1 Mini hardware I2C: D2 = GPIO4 (SDA), D1 = GPIO5 (SCL)
#define I2C_SDA_PIN       4   // D2
#define I2C_SCL_PIN       5   // D1

// --- 16x2 I2C LCD Settings (PCF8574 Backpack) ---
// Set LCD_I2C_ADDR to 0x00 to auto-detect 0x27 / 0x3F at boot
#define LCD_I2C_ADDR      0x00
#define LCD_COLS          16
#define LCD_ROWS          2

// --- Sensor Pins (Direct ESP8266, No ADS1115) ---
#define MQ135_ANALOG_PIN  A0  // MQ-135 Analog Out (via 4.7k / 10k voltage divider)
#define MQ2_DIGITAL_PIN   16  // D0 (GPIO16): MQ-2 Digital Out (HIGH / LOW)

// Most LM393 MQ-2 modules pull D0 LOW when gas exceeds pot threshold (Active LOW).
// Set to false if your MQ-2 module outputs HIGH when gas is detected.
#define MQ2_ACTIVE_LOW    true
#define MQ2_SAFE_MV       800.0f
#define MQ2_ALERT_MV      1650.0f

// --- Actuator & Trigger Pins ---
#define BUZZER_PIN         14 // D5: Piezo buzzer (Active HIGH)
#define LED_ALERT_PIN      12 // D6: Red alert LED (Active HIGH via 220 ohm)
#define BUTTON_TRIGGER_PIN 13 // D7: Push button to GND (INPUT_PULLUP)

// --- Sensor Heating & Sampling ---
#define QUICK_WARMUP_SEC  25  // Boot warm-up countdown (seconds)
#define SENSOR_SAMPLES    5   // Analog samples averaged per reading
#define SAMPLE_DELAY_MS   40  // Delay between samples (ms)

#endif // CONFIG_H
