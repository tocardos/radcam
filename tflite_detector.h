#pragma once
#include <string>
#include <vector>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <functional>
#include <cstdint>
#include "config.h"

// TFLite uses C API — more stable across versions
#include "tensorflow/lite/c/c_api.h"

struct Detection {
    float score;
    int   class_id;
    // bounding box in [0,1] coords: ymin xmin ymax xmax
    float ymin, xmin, ymax, xmax;
};

using DetectionCallback = std::function<void(
    const std::vector<Detection>&,
    const uint8_t* rgb_frame,   // the frame that produced detections
    int w, int h)>;

class TFLiteDetector {
public:
    explicit TFLiteDetector(const std::string& model_path,
                            const std::string& labels_path,
                            DetectionCallback cb);
    ~TFLiteDetector();

    // Called from camera lores callback — non-blocking.
    // Drops frame if inference is already running.
    void submitFrame(const uint8_t* rgb, int w, int h);

    void stop();

private:
    void inferenceLoop();
    std::vector<std::string> loadLabels(const std::string& path);

    TfLiteModel*       model_    = nullptr;
    TfLiteInterpreter* interp_   = nullptr;
    TfLiteInterpreterOptions* opts_ = nullptr;

    std::vector<std::string> labels_;
    DetectionCallback        callback_;

    // Single-slot frame queue — newest frame wins
    struct FrameSlot {
        std::vector<uint8_t> data;
        int w = 0, h = 0;
        bool ready = false;
    };
    FrameSlot              pending_;
    std::mutex             frame_mutex_;
    std::condition_variable frame_cv_;

    std::thread  thread_;
    std::atomic<bool> running_{false};
};
