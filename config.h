#pragma once
#include <string>

// ── Camera ───────────────────────────────────────────────────
constexpr int CAM_HQ_W       = 1920;
constexpr int CAM_HQ_H       = 1080;
constexpr int CAM_LQ_W       = 300;
constexpr int CAM_LQ_H       = 300;
constexpr int CAM_FPS        = 10;
constexpr int CAM_BITRATE_HQ = 2'000'000;
constexpr int INFERENCE_EVERY_N_FRAMES   = 4;    // process 1 in every N lores frames
// Camera orientation (180° upside-down = both true)
constexpr bool CAM_HFLIP    = true;
constexpr bool CAM_VFLIP    = true;

// ── Preroll ───────────────────────────────────────────────────
constexpr int PREROLL_SECONDS = 2;
// max bytes per NAL unit — conservatively sized
constexpr size_t MAX_NAL_SIZE = 128'000;

// ── Recording ─────────────────────────────────────────────────
const std::string RECORDING_DIR  = "/home/django/recordings";
const std::string SNAPSHOT_DIR   = "/home/django/snapshots";

// ── TFLite ────────────────────────────────────────────────────
const std::string TFLITE_MODEL   = "/usr/share/models/detect.tflite";
const std::string TFLITE_LABELS  = "/usr/share/models/labelmap.txt";
constexpr float   DETECT_THRESH  = 0.5f;
constexpr int     PERSON_CLASS   = 0;   // COCO label 0 = person

// ── GPIO ─────────────────────────────────────────────────────
#define GPIO_CHIP       "gpiochip0"
constexpr int GPIO_RADAR = 22; //17;
constexpr int GPIO_LED   = 27;
constexpr int LED_ON_SEC = 10;

// ── MQTT ─────────────────────────────────────────────────────
const std::string MQTT_HOST    = "192.168.50.211";
constexpr int     MQTT_PORT    = 1883;
const std::string MQTT_TOPIC   = "camera/front_door/detection";

// ── Alert script ─────────────────────────────────────────────
const std::string ALERT_SCRIPT = "/home/django/development/cam/camera_radar/send_alert.py";
