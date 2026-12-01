#pragma once
#include <cstdint>
#include <thread>
#include <mutex>
#include <vector>
#include <atomic>

// Minimal MJPEG-over-HTTP server
// Converts RGB frames to JPEG and streams them to any browser
// at http://<pi-ip>:8080/stream
// Only intended for camera positioning — disable in production

class PreviewServer {
public:
    explicit PreviewServer(int port = 8080);
    ~PreviewServer();

    // Called from lores callback with raw RGB data
    void pushFrame(const uint8_t* rgb, int w, int h);

    void start();
    void stop();

private:
    void serverThread();
    void handleClient(int client_fd);
    std::vector<uint8_t> encodeJpeg(const uint8_t* rgb, int w, int h);

    int               port_;
    int               server_fd_ = -1;
    std::atomic<bool> running_{false};
    std::thread       thread_;

    // Latest JPEG frame — protected by mutex
    std::mutex            frame_mutex_;
    std::vector<uint8_t>  jpeg_frame_;
    int                   frame_w_ = 0;
    int                   frame_h_ = 0;
};
