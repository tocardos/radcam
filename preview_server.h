#pragma once
#include "config.h"
#include <cstdint>
#include <string>
#include <thread>
#include <mutex>
#include <vector>
#include <atomic>

//#ifdef RECORDING_DIR
//#define DEFAULT_PREVIEW_REC_DIR RECORDING_DIR
//#else
//#define DEFAULT_PREVIEW_REC_DIR "./recordings"
//#endif

// Minimal MJPEG + Recordings HTTP server for local/Tailscale inspection
// Only encodes/streams MJPEG frames while at least one /stream client is active.

class PreviewServer {
public:
    explicit PreviewServer(int port = 8080,
                           std::string recordings_dir = RECORDING_DIR);
    ~PreviewServer();

    // Called from lores callback with raw RGB data; skips encoding when idle
    void pushFrame(const uint8_t* rgb, int w, int h);

    // True when at least one client is actively consuming /stream
    bool hasStreamClients() const;

    void start();
    void stop();

private:
    void serverThread();
    void handleClient(int client_fd);
    std::vector<uint8_t> encodeJpeg(const uint8_t* rgb, int w, int h);

    void sendHttpResponse(int fd, int status_code, const std::string& status_text,
                          const std::string& content_type, const std::string& body,
                          const std::string& extra_headers = "");
    void handleIndex(int fd);
    void handleStream(int fd);
    void handlePlayPage(int fd, const std::string& raw_file);
    void handleFileDownload(int fd, const std::string& raw_file, bool inline_video);

    std::string sanitizeFilename(const std::string& raw_name) const;
    std::string urlDecode(const std::string& in) const;
    std::string extractQueryParam(const std::string& target, const std::string& key) const;
    std::string htmlEscape(const std::string& in) const;

    int               port_;
    std::string       recordings_dir_;
    int               server_fd_ = -1;
    std::atomic<bool> running_{false};
    std::atomic<int>  active_stream_clients_{0};
    std::thread       thread_;

    // Latest JPEG frame — protected by mutex
    std::mutex           frame_mutex_;
    std::vector<uint8_t> jpeg_frame_;
    int                  frame_w_ = 0;
    int                  frame_h_ = 0;
};