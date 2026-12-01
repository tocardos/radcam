#include "preview_server.h"
#include <iostream>
#include <sstream>
#include <cstring>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <thread>

// stb_image_write for JPEG encoding — header only
// Make sure stb_image_write.h is in your source tree
// Define this only once across the project — put it in alert_sender.cpp
// and just include without the define here
#include "stb_image_write.h"

// ── JPEG encoding ─────────────────────────────────────────────

// stb write callback — appends to a vector
static void stb_write_vec(void* ctx, void* data, int size) {
    auto* vec = static_cast<std::vector<uint8_t>*>(ctx);
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    vec->insert(vec->end(), bytes, bytes + size);
}

std::vector<uint8_t> PreviewServer::encodeJpeg(const uint8_t* rgb,
                                                int w, int h) {
    std::vector<uint8_t> out;
    out.reserve(w * h / 4);  // rough estimate
    // quality 70 — good enough for positioning, keeps bandwidth low
    stbi_write_jpg_to_func(stb_write_vec, &out, w, h, 3, rgb, 70);
    return out;
}

// ── Frame push ────────────────────────────────────────────────

void PreviewServer::pushFrame(const uint8_t* rgb, int w, int h) {
    auto jpeg = encodeJpeg(rgb, w, h);
    std::lock_guard<std::mutex> lock(frame_mutex_);
    jpeg_frame_ = std::move(jpeg);
    frame_w_ = w;
    frame_h_ = h;
}

// ── HTTP server ───────────────────────────────────────────────

PreviewServer::PreviewServer(int port) : port_(port) {}

PreviewServer::~PreviewServer() { stop(); }

void PreviewServer::start() {
    running_ = true;
    thread_  = std::thread(&PreviewServer::serverThread, this);
    std::cout << "[Preview] MJPEG server starting on port " << port_ << "\n";
    std::cout << "[Preview] Open http://<pi-ip>:" << port_ << "/stream in browser\n";
}

void PreviewServer::stop() {
    running_ = false;
    if (server_fd_ >= 0) { close(server_fd_); server_fd_ = -1; }
    if (thread_.joinable()) thread_.join();
}

void PreviewServer::serverThread() {
    server_fd_ = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd_ < 0) { perror("[Preview] socket"); return; }

    int opt = 1;
    setsockopt(server_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons(port_);

    if (bind(server_fd_, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("[Preview] bind"); return;
    }
    listen(server_fd_, 4);

    // Set accept timeout so we can check running_ periodically
    struct timeval tv{1, 0};  // 1 second
    setsockopt(server_fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    std::cout << "[Preview] Listening on port " << port_ << "\n";

    while (running_) {
        struct sockaddr_in client_addr{};
        socklen_t len = sizeof(client_addr);
        int client = accept(server_fd_,
                            (struct sockaddr*)&client_addr, &len);
        if (client < 0) continue;  // timeout or error — loop

        std::cout << "[Preview] Client connected: "
                  << inet_ntoa(client_addr.sin_addr) << "\n";

        // Handle each client in a detached thread so multiple
        // browser tabs can connect simultaneously
        std::thread([this, client]() {
            handleClient(client);
            close(client);
            std::cout << "[Preview] Client disconnected\n";
        }).detach();
    }
}

void PreviewServer::handleClient(int fd) {
    // Read HTTP request (we don't care about the path)
    char buf[1024] = {};
    recv(fd, buf, sizeof(buf) - 1, 0);

    std::string req(buf);
    bool is_stream = (req.find("GET /stream") != std::string::npos);
    bool is_root   = (req.find("GET / ") != std::string::npos ||
                      req.find("GET /index") != std::string::npos);

    if (is_root) {
        // Serve a minimal HTML page with auto-refresh
        const char* html =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/html\r\n\r\n"
            "<!DOCTYPE html><html><head>"
            "<title>Camera Preview</title>"
            "<style>body{background:#000;margin:0;display:flex;"
            "justify-content:center;align-items:center;height:100vh;}"
            "img{max-width:100%;max-height:100vh;}</style>"
            "</head><body>"
            "<img src='/stream' />"
            "</body></html>\r\n";
        send(fd, html, strlen(html), 0);
        return;
    }

    if (!is_stream) {
        const char* r404 = "HTTP/1.1 404 Not Found\r\n\r\n";
        send(fd, r404, strlen(r404), 0);
        return;
    }

    // MJPEG stream response
    const char* header =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n"
        "Cache-Control: no-cache\r\n"
        "Connection: close\r\n\r\n";
    send(fd, header, strlen(header), 0);

    // Stream frames until client disconnects or server stops
    while (running_) {
        std::vector<uint8_t> jpeg;
        {
            std::lock_guard<std::mutex> lock(frame_mutex_);
            if (jpeg_frame_.empty()) {
                // No frame yet — wait a bit
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            jpeg = jpeg_frame_;  // copy current frame
        }

        // MJPEG boundary + JPEG data
        std::ostringstream part;
        part << "--frame\r\n"
             << "Content-Type: image/jpeg\r\n"
             << "Content-Length: " << jpeg.size() << "\r\n\r\n";
        std::string part_str = part.str();

        if (send(fd, part_str.c_str(), part_str.size(), MSG_NOSIGNAL) < 0) break;
        if (send(fd, jpeg.data(), jpeg.size(), MSG_NOSIGNAL) < 0) break;
        if (send(fd, "\r\n", 2, MSG_NOSIGNAL) < 0) break;

        // ~10fps for preview — enough to position camera, low CPU cost
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}
