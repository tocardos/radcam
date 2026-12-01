#include "tflite_detector.h"
#include <fstream>
#include <iostream>
#include <chrono>
#include <cstring>

TFLiteDetector::TFLiteDetector(const std::string& model_path,
                                const std::string& labels_path,
                                DetectionCallback cb)
    : callback_(cb)
{
    labels_ = loadLabels(labels_path);

    model_ = TfLiteModelCreateFromFile(model_path.c_str());
    if (!model_) throw std::runtime_error("Failed to load TFLite model: " + model_path);

    opts_ = TfLiteInterpreterOptionsCreate();
    // Use all 4 cores for inference — TFLite XNNPACK delegate handles threading
    TfLiteInterpreterOptionsSetNumThreads(opts_, 4);

    interp_ = TfLiteInterpreterCreate(model_, opts_);
    if (!interp_) throw std::runtime_error("Failed to create TFLite interpreter");

    TfLiteInterpreterAllocateTensors(interp_);

    running_ = true;
    thread_  = std::thread(&TFLiteDetector::inferenceLoop, this);
    std::cout << "[TFLite] Initialized with model: " << model_path << "\n";
}

TFLiteDetector::~TFLiteDetector() {
    stop();
    if (interp_) TfLiteInterpreterDelete(interp_);
    if (model_)  TfLiteModelDelete(model_);
    if (opts_)   TfLiteInterpreterOptionsDelete(opts_);
}

void TFLiteDetector::stop() {
    running_ = false;
    frame_cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void TFLiteDetector::submitFrame(const uint8_t* rgb, int w, int h) {
    // Non-blocking — just replace pending frame, drop old one
    std::lock_guard<std::mutex> lock(frame_mutex_);
    pending_.data.assign(rgb, rgb + w * h * 3);
    pending_.w     = w;
    pending_.h     = h;
    pending_.ready = true;
    frame_cv_.notify_one();
}

void TFLiteDetector::inferenceLoop() {
    std::cout << "[TFLite] Inference thread started\n";

    while (running_) {
        // Wait for a frame
        std::unique_lock<std::mutex> lock(frame_mutex_);
        frame_cv_.wait(lock, [this]{ return pending_.ready || !running_; });
        if (!running_) break;

        // Take the frame
        std::vector<uint8_t> frame_data = std::move(pending_.data);
        int w = pending_.w;
        int h = pending_.h;
        pending_.ready = false;
        lock.unlock();

        auto t0 = std::chrono::steady_clock::now();

        // Copy into input tensor
        // MobileNet SSD expects uint8 RGB 300x300
        TfLiteTensor* input = TfLiteInterpreterGetInputTensor(interp_, 0);
        memcpy(TfLiteTensorData(input), frame_data.data(),
               frame_data.size());

        if (TfLiteInterpreterInvoke(interp_) != kTfLiteOk) {
            std::cerr << "[TFLite] Inference failed\n";
            continue;
        }

        // Parse SSD MobileNet outputs:
        // [0] = boxes    [N,4] float  (ymin xmin ymax xmax, normalised)
        // [1] = classes  [N]   float
        // [2] = scores   [N]   float
        // [3] = count    [1]   float
        const TfLiteTensor* boxes   = TfLiteInterpreterGetOutputTensor(interp_, 0);
        const TfLiteTensor* classes = TfLiteInterpreterGetOutputTensor(interp_, 1);
        const TfLiteTensor* scores  = TfLiteInterpreterGetOutputTensor(interp_, 2);
        const TfLiteTensor* count   = TfLiteInterpreterGetOutputTensor(interp_, 3);

        int n = (int)*static_cast<const float*>(TfLiteTensorData(count));
        const float* pboxes   = static_cast<const float*>(TfLiteTensorData(boxes));
        const float* pclasses = static_cast<const float*>(TfLiteTensorData(classes));
        const float* pscores  = static_cast<const float*>(TfLiteTensorData(scores));

        std::vector<Detection> detections;
        for (int i = 0; i < n; i++) {
            if (pscores[i] < DETECT_THRESH) continue;
            Detection d;
            d.score    = pscores[i];
            d.class_id = (int)pclasses[i];
            d.ymin     = pboxes[i * 4 + 0];
            d.xmin     = pboxes[i * 4 + 1];
            d.ymax     = pboxes[i * 4 + 2];
            d.xmax     = pboxes[i * 4 + 3];
            detections.push_back(d);
        }

        auto t1 = std::chrono::steady_clock::now();
        float ms = std::chrono::duration<float, std::milli>(t1 - t0).count();
        std::cout << "[TFLite] Inference: " << ms << "ms, detections: "
                  << detections.size() << "\n";

        if (!detections.empty())
            callback_(detections, frame_data.data(), w, h);
    }

    std::cout << "[TFLite] Inference thread exiting\n";
}

std::vector<std::string> TFLiteDetector::loadLabels(const std::string& path) {
    std::vector<std::string> labels;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line))
        labels.push_back(line);
    return labels;
}
