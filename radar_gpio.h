#pragma once
#include <gpiod.h>
#include <thread>
#include <atomic>
#include <functional>

using RadarCallback = std::function<void()>;

class RadarGPIO {
public:
    RadarGPIO(RadarCallback on_detect);
    ~RadarGPIO();
    void ledOn();
    void ledOff();

private:
    void radarThread();

    struct gpiod_chip* chip_   = nullptr;
    struct gpiod_line_request* radar_req_   = nullptr;  // input + edge detect
    struct gpiod_line_request* led_req_     = nullptr;  // output
    struct gpiod_edge_event_buffer* ev_buf_ = nullptr;
    struct gpiod_line* radar_  = nullptr;
    struct gpiod_line* led_    = nullptr;

    RadarCallback callback_;
    std::thread   thread_;
    std::atomic<bool> running_{false};
};
