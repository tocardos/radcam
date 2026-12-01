#include "radar_gpio.h"
#include "config.h"
#include <iostream>
#include <chrono>
#include <thread>

// ── helpers to open a line request ───────────────────────────

// Open a single line as rising-edge input
static struct gpiod_line_request*
request_input_edge(struct gpiod_chip* chip, unsigned int offset,
                   const char* consumer)
{
    struct gpiod_line_settings* settings = gpiod_line_settings_new();
    gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_INPUT);
    gpiod_line_settings_set_edge_detection(settings, GPIOD_LINE_EDGE_RISING);
    // optional: internal pull-down so pin doesn't float
    //gpiod_line_settings_set_bias(settings, GPIOD_LINE_BIAS_PULL_DOWN);

    struct gpiod_line_config* line_cfg = gpiod_line_config_new();
    unsigned int offsets[] = { offset };
    gpiod_line_config_add_line_settings(line_cfg, offsets, 1, settings);

    struct gpiod_request_config* req_cfg = gpiod_request_config_new();
    gpiod_request_config_set_consumer(req_cfg, consumer);

    struct gpiod_line_request* req =
        gpiod_chip_request_lines(chip, req_cfg, line_cfg);

    gpiod_line_settings_free(settings);
    gpiod_line_config_free(line_cfg);
    gpiod_request_config_free(req_cfg);

    return req;  // nullptr on failure
}

// Open a single line as output with initial value
static struct gpiod_line_request*
request_output(struct gpiod_chip* chip, unsigned int offset,
               const char* consumer, int initial_value)
{
    struct gpiod_line_settings* settings = gpiod_line_settings_new();
    gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_OUTPUT);
    gpiod_line_settings_set_output_value(settings,
        initial_value ? GPIOD_LINE_VALUE_ACTIVE : GPIOD_LINE_VALUE_INACTIVE);

    struct gpiod_line_config* line_cfg = gpiod_line_config_new();
    unsigned int offsets[] = { offset };
    gpiod_line_config_add_line_settings(line_cfg, offsets, 1, settings);

    struct gpiod_request_config* req_cfg = gpiod_request_config_new();
    gpiod_request_config_set_consumer(req_cfg, consumer);

    struct gpiod_line_request* req =
        gpiod_chip_request_lines(chip, req_cfg, line_cfg);

    gpiod_line_settings_free(settings);
    gpiod_line_config_free(line_cfg);
    gpiod_request_config_free(req_cfg);

    return req;
}

// ── RadarGPIO ────────────────────────────────────────────────

RadarGPIO::RadarGPIO(RadarCallback on_detect) : callback_(on_detect)
{
    // v2: open by path, not by name
    chip_ = gpiod_chip_open("/dev/gpiochip0");
    if (!chip_)
        throw std::runtime_error("Cannot open /dev/gpiochip0");

    radar_req_ = request_input_edge(chip_, GPIO_RADAR, "radar");
    if (!radar_req_)
        throw std::runtime_error("Cannot request radar GPIO line");

    led_req_ = request_output(chip_, GPIO_LED, "led", 0);
    if (!led_req_)
        throw std::runtime_error("Cannot request LED GPIO line");

    // Event buffer — capacity 4 is plenty for our use
    ev_buf_ = gpiod_edge_event_buffer_new(4);
    if (!ev_buf_)
        throw std::runtime_error("Cannot create edge event buffer");

    running_ = true;
    thread_  = std::thread(&RadarGPIO::radarThread, this);
    std::cout << "[GPIO] Initialized (radar=GPIO" << GPIO_RADAR
              << ", led=GPIO" << GPIO_LED << ")\n";
}

RadarGPIO::~RadarGPIO() {
    running_ = false;
    if (thread_.joinable()) thread_.join();

    if (led_req_) {
        // Make sure LED is off
        unsigned int off[] = { (unsigned)GPIO_LED };
        enum gpiod_line_value vals[] = { GPIOD_LINE_VALUE_INACTIVE };
        gpiod_line_request_set_values_subset(led_req_, 1, off, vals);
        gpiod_line_request_release(led_req_);
    }
    if (radar_req_)  gpiod_line_request_release(radar_req_);
    if (ev_buf_)     gpiod_edge_event_buffer_free(ev_buf_);
    if (chip_)       gpiod_chip_close(chip_);
}

void RadarGPIO::ledOn() {
    unsigned int offsets[] = { (unsigned)GPIO_LED };
    enum gpiod_line_value vals[] = { GPIOD_LINE_VALUE_ACTIVE };
    gpiod_line_request_set_values_subset(led_req_, 1, offsets, vals);
}

void RadarGPIO::ledOff() {
    unsigned int offsets[] = { (unsigned)GPIO_LED };
    enum gpiod_line_value vals[] = { GPIOD_LINE_VALUE_INACTIVE };
    gpiod_line_request_set_values_subset(led_req_, 1, offsets, vals);
}

void RadarGPIO::radarThread() {
    using namespace std::chrono;
    auto last = steady_clock::now() - seconds(60);
    constexpr int COOLDOWN_SEC = 15;

    // Get the file descriptor for poll-style waiting
    int fd = gpiod_line_request_get_fd(radar_req_);

    std::cout << "[Radar] Thread started, waiting for events on GPIO"
              << GPIO_RADAR << "\n";

    while (running_) {
        // Wait up to 500ms using the v2 timeout (nanoseconds)
        int ret = gpiod_line_request_wait_edge_events(
                      radar_req_, 500'000'000LL);  // 500ms in ns

        if (ret < 0) {
            std::cerr << "[Radar] wait error\n";
            break;
        }
        if (ret == 0) continue;  // timeout — loop and recheck running_

        // Read all pending events into buffer
        int n = gpiod_line_request_read_edge_events(
                    radar_req_, ev_buf_, 4);
        if (n < 0) {
            std::cerr << "[Radar] read error\n";
            continue;
        }

        for (int i = 0; i < n; i++) {
            struct gpiod_edge_event* ev =
                gpiod_edge_event_buffer_get_event(ev_buf_, i);

            if (gpiod_edge_event_get_event_type(ev) !=
                GPIOD_EDGE_EVENT_RISING_EDGE)
                continue;

            auto now = steady_clock::now();
            if (duration_cast<seconds>(now - last).count() < COOLDOWN_SEC) {
                std::cout << "[Radar] Detection (cooldown active)\n";
                continue;
            }
            last = now;
            std::cout << "[Radar] Detection!\n";
            callback_();
        }
    }
    std::cout << "[Radar] Thread exiting\n";
}
