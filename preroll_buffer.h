#pragma once
#include <vector>
#include <deque>
#include <mutex>
#include <cstring>
#include <cstdint>
#include <chrono>
#include "config.h"

struct NalUnit {
    std::vector<uint8_t> data;
    std::chrono::steady_clock::time_point ts;
    bool is_keyframe;
};

// Lock-free circular preroll — continuously holds last PREROLL_SECONDS
// of H264 NAL units. Safe to write from camera thread, drain from
// recording thread under mutex.
class PrerollBuffer {
public:
    PrerollBuffer() {
        // pre-allocate ~PREROLL_SECONDS * fps * avg_nal_size
        max_units_ = PREROLL_SECONDS * CAM_FPS * 2;
    }

    void push(const uint8_t* data, size_t len, bool keyframe) {
        NalUnit unit;
        unit.data.assign(data, data + len);
        unit.ts = std::chrono::steady_clock::now();
        unit.is_keyframe = keyframe;

        std::lock_guard<std::mutex> lock(mutex_);
        buf_.push_back(std::move(unit));
        // evict oldest if over capacity
        while ((int)buf_.size() > max_units_)
            buf_.pop_front();
    }

    // Drain all buffered units — caller owns the result
    std::deque<NalUnit> drain() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::deque<NalUnit> out;
        out.swap(buf_);
        return out;
    }

    // Peek without draining — for preroll copy
    std::deque<NalUnit> snapshot() {
        std::lock_guard<std::mutex> lock(mutex_);
        return buf_;  // copy
    }

private:
    std::deque<NalUnit> buf_;
    std::mutex mutex_;
    int max_units_;
};
