#include <iostream>
#include <atomic>
#include <csignal>
#include <thread>
#include <mutex>
#include <fstream>
#include <filesystem>
#include <chrono>
#include <optional>
#include <vector>
#include <sstream>
#include <iomanip>
#include <ctime>
#include <memory>
#include <string>
#include <cstdlib>

#include "config.h"
#include "preroll_buffer.h"
#include "tflite_detector.h"
#include "radar_gpio.h"
#include "alert_sender.h"

// libcamlite
#include "../libcamlite/src/libcamlite.hpp"
#include "preview_server.h"

#ifndef SEND_RADAR_ONLY_ALERTS
#define SEND_RADAR_ONLY_ALERTS 0
#endif

#ifndef CAM_HFLIP
#define CAM_HFLIP true
#endif

#ifndef CAM_VFLIP
#define CAM_VFLIP true
#endif

using namespace libcamlite;

// ── Global state ─────────────────────────────────────────────
static std::atomic<bool> g_running{true};

// State machine
enum class State { IDLE, RADAR_TRIGGERED, RECORDING, COOLDOWN };
static std::atomic<State> g_state{State::IDLE};

static PrerollBuffer   g_preroll;
static AlertSender*    g_alert   = nullptr;
static RadarGPIO*      g_radar   = nullptr;

// Recording file handle + mutex
static std::mutex          g_rec_mutex;
static std::ofstream       g_rec_file;
static std::string         g_rec_path;

// Best detection this event (highest score person frame)
struct BestShot {
    std::vector<uint8_t> rgb;
    int w = 0, h = 0;
    float score = 0.0f;
};
static BestShot   g_best_shot;
static std::mutex g_best_mutex;

// ── Helpers ──────────────────────────────────────────────────
static std::string makeRecordingPath() {
    std::filesystem::create_directories(RECORDING_DIR);
    auto now = std::time(nullptr);
    auto tm  = *std::localtime(&now);
    std::ostringstream ss;
    ss << RECORDING_DIR << "/rec_"
       << std::put_time(&tm, "%Y%m%d_%H%M%S") << ".h264";
    return ss.str();
}

static void startRecording() {
    std::lock_guard<std::mutex> lock(g_rec_mutex);
    g_rec_path = makeRecordingPath();
    g_rec_file.open(g_rec_path, std::ios::binary);
    if (!g_rec_file.is_open()) {
        std::cerr << "[Rec] Failed to open: " << g_rec_path << "\n";
        return;
    }

    // Write preroll first — find last keyframe and write from there
    // so the file starts with a valid IDR frame
    auto preroll = g_preroll.snapshot();
    bool found_key = false;
    size_t key_idx = 0;
    for (size_t i = preroll.size(); i-- > 0;) {
        if (preroll[i].is_keyframe) { key_idx = i; found_key = true; break; }
    }
    if (found_key) {
        for (size_t i = key_idx; i < preroll.size(); i++)
            g_rec_file.write(reinterpret_cast<const char*>(preroll[i].data.data()),
                             preroll[i].data.size());
        std::cout << "[Rec] Wrote " << (preroll.size() - key_idx)
                  << " preroll NAL units, starting from keyframe\n";
    }
    std::cout << "[Rec] Recording started: " << g_rec_path << "\n";
}

static void remuxH264ToMp4Async(std::string h264_path) {
    std::thread([h264_path = std::move(h264_path)]() {
        namespace fs = std::filesystem;
        std::error_code ec;
        if (!fs::exists(h264_path, ec) || fs::file_size(h264_path, ec) == 0) {
            std::cerr << "[Rec] Skipping remux, empty or missing file: " << h264_path << "\n";
            return;
        }

        fs::path p(h264_path);
        fs::path mp4_path = p;
        mp4_path.replace_extension(".mp4");

        std::ostringstream cmd;
        cmd << "ffmpeg -y -loglevel error -fflags +genpts -r " << CAM_FPS
            << " -i \"" << p.string() << "\""
            << " -c:v copy -movflags frag_keyframe+empty_moov "
            << "\"" << mp4_path.string() << "\"";

        int rc = std::system(cmd.str().c_str());
        if (rc == 0 && fs::exists(mp4_path, ec) && fs::file_size(mp4_path, ec) > 0) {
            fs::remove(p, ec);
            std::cout << "[Rec] Remuxed to playable MP4: " << mp4_path.string() << "\n";
        } else {
            std::cerr << "[Rec] ffmpeg remux failed (rc=" << rc
                      << "), keeping raw file: " << p.string() << "\n";
        }
    }).detach();
}

static void stopRecording() {
    std::string finished_path;
    {
        std::lock_guard<std::mutex> lock(g_rec_mutex);
        if (g_rec_file.is_open()) {
            g_rec_file.close();
            finished_path = g_rec_path;
            std::cout << "[Rec] Stopped: " << g_rec_path << "\n";
        }
    }
    if (!finished_path.empty()) {
        remuxH264ToMp4Async(std::move(finished_path));
    }
}

static void writeRecordingNal(const uint8_t* data, size_t len) {
    std::lock_guard<std::mutex> lock(g_rec_mutex);
    if (g_rec_file.is_open())
        g_rec_file.write(reinterpret_cast<const char*>(data), len);
}

// ── Radar detection callback ──────────────────────────────────
static void onRadarDetect() {
    State expected = State::IDLE;
    if (!g_state.compare_exchange_strong(expected, State::RADAR_TRIGGERED))
        return;  // already active

    std::cout << "[State] RADAR -> TRIGGERED\n";

    if (g_radar)
        g_radar->ledOn();

    // Reset best shot for this event while preserving reserved capacity
    {
        std::lock_guard<std::mutex> lock(g_best_mutex);
        g_best_shot.rgb.clear();
        g_best_shot.w = 0;
        g_best_shot.h = 0;
        g_best_shot.score = 0.0f;
    }

    startRecording();
    g_state.store(State::RECORDING);
    std::cout << "[State] RECORDING started\n";
}

// ── TFLite person detection callback ─────────────────────────
static void onPersonDetected(const std::vector<Detection>& detections,
                              const uint8_t* rgb, int w, int h) {
    if (g_state.load() != State::RECORDING) return;

    for (const auto& d : detections) {
        if (d.class_id != PERSON_CLASS) continue;
        std::cout << "[TFLite] Person detected! Score: " << d.score << "\n";

        // Keep best shot (highest confidence)
        std::lock_guard<std::mutex> lock(g_best_mutex);
        if (d.score > g_best_shot.score) {
            g_best_shot.score = d.score;
            g_best_shot.rgb.assign(rgb, rgb + static_cast<size_t>(w) * h * 3);
            g_best_shot.w = w;
            g_best_shot.h = h;
        }
        break;  // one person per frame is enough
    }
}

// ── Recording timeout thread ──────────────────────────────────
// Stops recording after N seconds, then sends alert with best shot
static void recordingTimerThread() {
    constexpr int REC_SECONDS  = 20;  // max recording duration
    constexpr int COOLDOWN_SEC = 30;

    std::optional<std::chrono::steady_clock::time_point> rec_start;

    while (g_running.load()) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!g_running.load()) break;

        if (g_state.load() != State::RECORDING) {
            rec_start.reset();
            continue;
        }

        const auto now = std::chrono::steady_clock::now();
        if (!rec_start.has_value()) {
            rec_start = now;
            continue;
        }

        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            now - *rec_start).count();

        if (elapsed < REC_SECONDS) continue;

        rec_start.reset();

        // Wrap up recording
        stopRecording();
        if (g_radar)
            g_radar->ledOff();
        g_state.store(State::COOLDOWN);
        std::cout << "[State] COOLDOWN\n";

        // Send alert if we got a person
        BestShot best;
        {
            std::lock_guard<std::mutex> lock(g_best_mutex);
            best = g_best_shot;
        }
        if (best.score > 0.0f && g_alert) {
            std::string snap = g_alert->saveSnapshot(
                best.rgb.data(), best.w, best.h, best.score);
            g_alert->publishMQTT(snap, best.score);
            g_alert->sendPushNotification(snap, best.score);
        } else {
            std::cout << "[Alert] No person confirmed, no person alert sent\n";
#if SEND_RADAR_ONLY_ALERTS
            if (g_alert)
                g_alert->publishMQTT("", 0.0f);
#endif
        }

        // Cooldown before allowing next trigger, exiting promptly if shutdown requested
        for (int s = 0; s < COOLDOWN_SEC && g_running.load(); ++s) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }

        if (g_running.load()) {
            g_state.store(State::IDLE);
            std::cout << "[State] IDLE\n";
        }
    }

    stopRecording();
}

// ── Signal handler ────────────────────────────────────────────
static void onSignal(int) { g_running.store(false); }

// ── Main ──────────────────────────────────────────────────────
int main(int argc, char* argv[]) {
    signal(SIGINT,  onSignal);
    signal(SIGTERM, onSignal);

    std::cout << "[Main] Starting camera radar system\n";
    bool preview_mode = false;
    for (int i = 1; i < argc; i++) {
        if (std::string(argv[i]) == "--preview")
            preview_mode = true;
    }

    // Pre-reserve buffer for low-res RGB best shot to avoid per-event heap churn
    {
        std::lock_guard<std::mutex> lock(g_best_mutex);
        g_best_shot.rgb.reserve(static_cast<size_t>(CAM_LQ_W) * CAM_LQ_H * 3);
    }

    // Init alert sender (MQTT)
    AlertSender alert;
    g_alert = &alert;

    // Init radar GPIO
    RadarGPIO radar(onRadarDetect);
    g_radar = &radar;

    // Init TFLite detector
    TFLiteDetector detector(TFLITE_MODEL, TFLITE_LABELS, onPersonDetected);

    // Start recording timer thread
    std::thread timer_thread(recordingTimerThread);

    // Create preview server (only starts if --preview passed)
    std::unique_ptr<PreviewServer> preview;
    if (preview_mode) {
        preview = std::make_unique<PreviewServer>(8080);
        preview->start();
        std::cout << "[Main] PREVIEW MODE - open http://<pi-ip>:8080 in browser\n";
        std::cout << "[Main] Radar and TFLite inference disabled in preview mode\n";
    }

    // Init libcamlite
    LibCamLite cam;
    cam.setTransform(CAM_HFLIP, CAM_VFLIP);

    // H264 config
    H264Params h264Config;
    h264Config.stream.width     = CAM_HQ_W;
    h264Config.stream.height    = CAM_HQ_H;
    h264Config.stream.framerate = CAM_FPS;
    h264Config.stream.format    = STREAM_FORMAT_H264;
    h264Config.bitrate          = "2mbps";
    h264Config.intraPeriod      = 30;
    h264Config.profile          = "baseline";

    // H264 callback — exact signature: (uint8_t*, size_t, int64_t, bool)
    cam.setupH264Stream(h264Config,
        [](uint8_t* mem, size_t size, int64_t timestamp_us, bool keyframe) {
            (void)timestamp_us;
            g_preroll.push(mem, size, keyframe);
            if (g_state.load() == State::RECORDING)
                writeRecordingNal(mem, size);
        });

    // Lores config
    LowResParams loresConfig;
    loresConfig.stream.width   = CAM_LQ_W;
    loresConfig.stream.height  = CAM_LQ_H;
    loresConfig.stream.format  = STREAM_FORMAT_RGB;

    // Lores callback — exact signature: (uint8_t*, size_t)
    static std::atomic<int> g_lores_frame_count{0};
    cam.setupLowresStream(loresConfig,
        [&detector, &preview, preview_mode](uint8_t* mem, size_t size) {
            (void)size;

            // Always feed preview if in preview mode
            if (preview_mode && preview) {
                preview->pushFrame(mem, CAM_LQ_W, CAM_LQ_H);
            }

            // Rate-limit inference to every Nth frame
            int count = g_lores_frame_count.fetch_add(1);
            if (count % INFERENCE_EVERY_N_FRAMES != 0) return;

            State st = g_state.load();
            if (st == State::RECORDING || st == State::RADAR_TRIGGERED)
                detector.submitFrame(mem, CAM_LQ_W, CAM_LQ_H);
        });

    // start(false) = blocking, start(true) = detached thread
    std::thread cam_thread([&cam]() {
        cam.start(false);
    });
    std::cout << "[Main] Camera started\n";

    // Main loop
    while (g_running.load())
        std::this_thread::sleep_for(std::chrono::milliseconds(200));

    std::cout << "[Main] Shutting down...\n";
    cam.stop();
    if (cam_thread.joinable())
        cam_thread.join();
    detector.stop();
    if (timer_thread.joinable())
        timer_thread.join();

    return 0;
}