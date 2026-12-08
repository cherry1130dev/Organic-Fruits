/**
 * ============================================================================
 * IoT Pesticide Detection - ESP32-CAM Video Stream Configuration
 * ============================================================================
 * Note: ESP32-CAM runs as an independent Wi-Fi MJPEG streamer + /capture node.
 * No laptop IP needs to be edited here! Just enter the ESP32-CAM IP shown in
 * Serial Monitor directly into the web dashboard.
 */

#ifndef CONFIG_H
#define CONFIG_H

// --- WiFi Settings ---
#define WIFI_SSID       "Easitronics"
#define WIFI_PASSWORD   "123456789"
#define WIFI_TIMEOUT_MS 20000

// --- ESP32-CAM Live MJPEG Stream & Capture Port ---
// Live Stream:   http://<ESP32_IP>:81/stream
// Single Photo:  http://<ESP32_IP>:81/capture
#define STREAM_PORT     81

#endif // CONFIG_H
