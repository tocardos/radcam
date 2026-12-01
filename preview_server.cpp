#include "preview_server.h"
#include <iostream>
#include <sstream>
#include <fstream>
#include <filesystem>
#include <algorithm>
#include <iomanip>
#include <cstring>
#include <cctype>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <chrono>

namespace fs = std::filesystem;

// stb_image_write for JPEG encoding — header only
// Define STB_IMAGE_WRITE_IMPLEMENTATION once in alert_sender.cpp
#include "stb_image_write.h"

namespace {

bool sendAll(int fd, const void* data, size_t len) {
    const auto* ptr = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, ptr + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

std::string formatBytes(uintmax_t bytes) {
    std::ostringstream oss;
    if (bytes < 1024) {
        oss << bytes << " B";
    } else if (bytes < 1024ULL * 1024ULL) {
        oss << std::fixed << std::setprecision(1) << (bytes / 1024.0) << " KB";
    } else {
        oss << std::fixed << std::setprecision(1)
            << (bytes / (1024.0 * 1024.0)) << " MB";
    }
    return oss.str();
}

} // namespace

// ── JPEG encoding ─────────────────────────────────────────────

static void stb_write_vec(void* ctx, void* data, int size) {
    auto* vec = static_cast<std::vector<uint8_t>*>(ctx);
    const auto* bytes = static_cast<const uint8_t*>(data);
    vec->insert(vec->end(), bytes, bytes + size);
}

std::vector<uint8_t> PreviewServer::encodeJpeg(const uint8_t* rgb,
                                                int w, int h) {
    std::vector<uint8_t> out;
    out.reserve(static_cast<size_t>(w) * static_cast<size_t>(h) / 4);
    stbi_write_jpg_to_func(stb_write_vec, &out, w, h, 3, rgb, 70);
    return out;
}

// ── Frame push ────────────────────────────────────────────────

bool PreviewServer::hasStreamClients() const {
    return active_stream_clients_.load(std::memory_order_acquire) > 0;
}

void PreviewServer::pushFrame(const uint8_t* rgb, int w, int h) {
    // Skip JPEG encoding completely when nobody is actively viewing /stream
    if (!hasStreamClients() || !rgb || w <= 0 || h <= 0)
        return;

    auto jpeg = encodeJpeg(rgb, w, h);
    std::lock_guard<std::mutex> lock(frame_mutex_);
    jpeg_frame_ = std::move(jpeg);
    frame_w_ = w;
    frame_h_ = h;
}

// ── HTTP server ───────────────────────────────────────────────

PreviewServer::PreviewServer(int port, std::string recordings_dir)
    : port_(port), recordings_dir_(std::move(recordings_dir)) {}

PreviewServer::~PreviewServer() { stop(); }

void PreviewServer::start() {
    running_.store(true, std::memory_order_release);
    thread_ = std::thread(&PreviewServer::serverThread, this);
    std::cout << "[Preview] Server starting on port " << port_
              << " (recordings: " << recordings_dir_ << ")\n";
    std::cout << "[Preview] Open http://<pi-ip>:" << port_
              << "/ for on-demand stream & recordings\n";
}

void PreviewServer::stop() {
    running_.store(false, std::memory_order_release);
    if (server_fd_ >= 0) {
        shutdown(server_fd_, SHUT_RDWR);
        close(server_fd_);
        server_fd_ = -1;
    }
    if (thread_.joinable())
        thread_.join();
}

void PreviewServer::serverThread() {
    server_fd_ = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd_ < 0) {
        perror("[Preview] socket");
        return;
    }

    int opt = 1;
    setsockopt(server_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons(static_cast<uint16_t>(port_));

    if (bind(server_fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        perror("[Preview] bind");
        close(server_fd_);
        server_fd_ = -1;
        return;
    }
    listen(server_fd_, 8);

    struct timeval tv{1, 0};
    setsockopt(server_fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    std::cout << "[Preview] Listening on port " << port_ << "\n";

    while (running_.load(std::memory_order_acquire)) {
        struct sockaddr_in client_addr{};
        socklen_t len = sizeof(client_addr);
        int client = accept(server_fd_,
                            reinterpret_cast<struct sockaddr*>(&client_addr), &len);
        if (client < 0) continue;

        std::cout << "[Preview] Client connected: "
                  << inet_ntoa(client_addr.sin_addr) << "\n";

        std::thread([this, client]() {
            handleClient(client);
            close(client);
            std::cout << "[Preview] Client disconnected\n";
        }).detach();
    }

    if (server_fd_ >= 0) {
        close(server_fd_);
        server_fd_ = -1;
    }
}

void PreviewServer::sendHttpResponse(int fd, int status_code,
                                     const std::string& status_text,
                                     const std::string& content_type,
                                     const std::string& body,
                                     const std::string& extra_headers) {
    std::ostringstream oss;
    oss << "HTTP/1.1 " << status_code << " " << status_text << "\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Cache-Control: no-cache\r\n"
        << "Connection: close\r\n"
        << extra_headers
        << "\r\n";
    std::string hdr = oss.str();
    sendAll(fd, hdr.data(), hdr.size());
    if (!body.empty())
        sendAll(fd, body.data(), body.size());
}

std::string PreviewServer::urlDecode(const std::string& in) const {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '+' ) {
            out.push_back(' ');
        } else if (in[i] == '%' && i + 2 < in.size() &&
                   std::isxdigit(static_cast<unsigned char>(in[i + 1])) &&
                   std::isxdigit(static_cast<unsigned char>(in[i + 2]))) {
            std::string hex = in.substr(i + 1, 2);
            out.push_back(static_cast<char>(std::strtol(hex.c_str(), nullptr, 16)));
            i += 2;
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

std::string PreviewServer::extractQueryParam(const std::string& target,
                                             const std::string& key) const {
    auto qpos = target.find('?');
    if (qpos == std::string::npos) return "";
    std::string query = target.substr(qpos + 1);
    size_t pos = 0;
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        std::string pair = (amp == std::string::npos)
            ? query.substr(pos)
            : query.substr(pos, amp - pos);
        auto eq = pair.find('=');
        if (eq != std::string::npos && pair.substr(0, eq) == key) {
            return urlDecode(pair.substr(eq + 1));
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return "";
}

std::string PreviewServer::sanitizeFilename(const std::string& raw_name) const {
    std::string base = fs::path(raw_name).filename().string();
    if (base.empty() || base == "." || base == "..") return "";
    for (char c : base) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) ||
              c == '_' || c == '-' || c == '.')) {
            return "";
        }
    }
    return base;
}

std::string PreviewServer::htmlEscape(const std::string& in) const {
    std::string out;
    out.reserve(in.size());
    for (char c : in) {
        switch (c) {
            case '&':  out += "&amp;"; break;
            case '<':  out += "&lt;"; break;
            case '>':  out += "&gt;"; break;
            case '"':  out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default:   out.push_back(c); break;
        }
    }
    return out;
}

void PreviewServer::handleIndex(int fd) {
    struct RecEntry {
        std::string name;
        uintmax_t size;
        std::filesystem::file_time_type mtime;
    };
    std::vector<RecEntry> files;

    std::error_code ec;
    if (fs::exists(recordings_dir_, ec) && fs::is_directory(recordings_dir_, ec)) {
        for (const auto& entry : fs::directory_iterator(recordings_dir_, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            std::string fname = entry.path().filename().string();
            std::string ext = entry.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ext == ".h264" || ext == ".mp4" || ext == ".mkv") {
                files.push_back({fname, entry.file_size(ec), entry.last_write_time(ec)});
            }
        }
    }

    std::sort(files.begin(), files.end(), [](const RecEntry& a, const RecEntry& b) {
        if (a.mtime != b.mtime) return a.mtime > b.mtime;
        return a.name > b.name;
    });

    std::ostringstream rows;
    if (files.empty()) {
        rows << "<tr><td colspan='3' class='muted'>No recordings found yet.</td></tr>\n";
    } else {
        for (const auto& f : files) {
            std::string esc_name = htmlEscape(f.name);
            rows << "<tr>"
                 << "<td><code>" << esc_name << "</code></td>"
                 << "<td>" << formatBytes(f.size) << "</td>"
                 << "<td class='actions'>"
                 << "<a class='btn' href='/play?file=" << esc_name << "'>Play</a> "
                 << "<a class='btn secondary' href='/download?file=" << esc_name << "' download>Download</a>"
                 << "</td>"
                 << "</tr>\n";
        }
    }

    std::ostringstream html;
    html << "<!DOCTYPE html><html><head><meta charset='utf-8'>"
         << "<meta name='viewport' content='width=device-width,initial-scale=1'>"
         << "<title>Camera & Recordings</title>"
         << "<style>"
         << "body{font-family:system-ui,sans-serif;background:#111;color:#eee;margin:0;padding:16px;}"
         << ".wrap{max-width:860px;margin:0 auto;}"
         << "h1,h2{margin:0 0 12px 0;font-weight:600;}"
         << ".card{background:#1b1b1b;border:1px solid #2d2d2d;border-radius:8px;padding:14px;margin-bottom:18px;}"
         << ".btn{display:inline-block;padding:7px 14px;border-radius:6px;background:#2563eb;color:#fff;"
         << "text-decoration:none;border:0;cursor:pointer;font-size:14px;}"
         << ".btn.stop{background:#b91c1c;}"
         << ".btn.secondary{background:#333;}"
         << ".muted{color:#9ca3af;font-size:13px;}"
         << "#streamBox{margin-top:12px;text-align:center;}"
         << "#streamImg{max-width:100%;max-height:60vh;border-radius:6px;display:none;background:#000;}"
         << "table{width:100%;border-collapse:collapse;}"
         << "th,td{text-align:left;padding:8px 6px;border-bottom:1px solid #282828;font-size:14px;}"
         << ".actions{white-space:nowrap;}"
         << "</style></head><body><div class='wrap'>"
         << "<div class='card'>"
         << "<h2>Live Camera Stream (On-Demand)</h2>"
         << "<p class='muted'>Idle uses 0 stream bandwidth/encoding until started.</p>"
         << "<button id='toggleBtn' class='btn' onclick='toggleStream()'>Start Stream</button> "
         << "<span id='statusText' class='muted'>Status: Stopped</span>"
         << "<div id='streamBox'><img id='streamImg' alt='Live Stream'/></div>"
         << "</div>"
         << "<div class='card'>"
         << "<h2>Recordings</h2>"
         << "<table><thead><tr><th>File</th><th>Size</th><th>Action</th></tr></thead><tbody>"
         << rows.str()
         << "</tbody></table></div>"
         << "</div>"
         << "<script>"
         << "let streaming=false;"
         << "function toggleStream(){"
         << " const img=document.getElementById('streamImg');"
         << " const btn=document.getElementById('toggleBtn');"
         << " const st=document.getElementById('statusText');"
         << " if(!streaming){"
         << "  streaming=true; img.src='/stream?t='+Date.now(); img.style.display='inline-block';"
         << "  btn.textContent='Stop Stream'; btn.classList.add('stop'); st.textContent='Status: Streaming';"
         << " } else {"
         << "  streaming=false; img.src=''; img.style.display='none';"
         << "  btn.textContent='Start Stream'; btn.classList.remove('stop'); st.textContent='Status: Stopped';"
         << " }"
         << "}"
         << "window.addEventListener('beforeunload',()=>{ const img=document.getElementById('streamImg'); if(img) img.src=''; });"
         << "</script></body></html>\n";

    sendHttpResponse(fd, 200, "OK", "text/html; charset=utf-8", html.str());
}

void PreviewServer::handlePlayPage(int fd, const std::string& raw_file) {
    std::string fname = sanitizeFilename(raw_file);
    if (fname.empty()) {
        sendHttpResponse(fd, 400, "Bad Request", "text/plain", "Invalid recording filename\n");
        return;
    }

    fs::path full_path = fs::path(recordings_dir_) / fname;
    std::error_code ec;
    if (!fs::exists(full_path, ec) || !fs::is_regular_file(full_path, ec)) {
        sendHttpResponse(fd, 404, "Not Found", "text/plain", "Recording not found\n");
        return;
    }
    std::string ext = full_path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::string src_mime = (ext == ".mp4") ? "video/mp4" : "video/H264";

    std::string esc_name = htmlEscape(fname);
    std::ostringstream html;
    html << "<!DOCTYPE html><html><head><meta charset='utf-8'>"
         << "<meta name='viewport' content='width=device-width,initial-scale=1'>"
         << "<title>Play " << esc_name << "</title>"
         << "<style>"
         << "body{font-family:system-ui,sans-serif;background:#111;color:#eee;margin:0;padding:16px;}"
         << ".wrap{max-width:860px;margin:0 auto;}"
         << "video{width:100%;max-height:70vh;background:#000;border-radius:8px;margin:12px 0;}"
         << ".btn{display:inline-block;padding:7px 14px;border-radius:6px;background:#2563eb;color:#fff;text-decoration:none;}"
         << ".muted{color:#9ca3af;font-size:13px;}"
         << "</style></head><body><div class='wrap'>"
         << "<p><a class='btn' href='/'>&larr; Back to Recordings</a> "
         << "<a class='btn' href='/download?file=" << esc_name << "' download>Download File</a></p>"
         << "<h3>" << esc_name << "</h3>"
         << "<video controls autoplay playsinline preload='metadata'>"
         
         << "<source src='/download?file=" << esc_name << "&inline=1' type='" << src_mime << "'>"
         << "</video>"
         << "<p class='muted'>Note: Raw Annex-B .h264 files may not play natively in all mobile browsers; "
         << "if playback does not start, download the file and open in VLC/mpv or remux to .mp4.</p>"
         << "</div></body></html>\n";

    sendHttpResponse(fd, 200, "OK", "text/html; charset=utf-8", html.str());
}

void PreviewServer::handleFileDownload(int fd, const std::string& raw_file, bool inline_video) {
    std::string fname = sanitizeFilename(raw_file);
    if (fname.empty()) {
        sendHttpResponse(fd, 400, "Bad Request", "text/plain", "Invalid filename\n");
        return;
    }

    fs::path full_path = fs::path(recordings_dir_) / fname;
    std::error_code ec;
    if (!fs::exists(full_path, ec) || !fs::is_regular_file(full_path, ec)) {
        sendHttpResponse(fd, 404, "Not Found", "text/plain", "File not found\n");
        return;
    }

    uintmax_t file_size = fs::file_size(full_path, ec);
    std::ifstream ifs(full_path, std::ios::binary);
    if (!ifs.is_open()) {
        sendHttpResponse(fd, 500, "Internal Server Error", "text/plain", "Unable to open recording\n");
        return;
    }

    std::string ext = full_path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    std::string mime = "application/octet-stream";
    if (ext == ".mp4") mime = "video/mp4";
    else if (ext == ".h264") mime = "video/H264";

    std::ostringstream hdr;
    hdr << "HTTP/1.1 200 OK\r\n"
        << "Content-Type: " << mime << "\r\n"
        << "Content-Length: " << file_size << "\r\n"
        << "Content-Disposition: " << (inline_video ? "inline" : "attachment")
        << "; filename=\"" << fname << "\"\r\n"
        << "Connection: close\r\n\r\n";
    std::string hdr_str = hdr.str();
    if (!sendAll(fd, hdr_str.data(), hdr_str.size())) return;

    char chunk[16384];
    while (running_.load(std::memory_order_acquire) && ifs.good()) {
        ifs.read(chunk, sizeof(chunk));
        std::streamsize got = ifs.gcount();
        if (got > 0) {
            if (!sendAll(fd, chunk, static_cast<size_t>(got))) break;
        }
    }
}

void PreviewServer::handleStream(int fd) {
    // RAII guard ensures active_stream_clients_ always decrements on disconnect/exit
    struct StreamGuard {
        std::atomic<int>& counter;
        explicit StreamGuard(std::atomic<int>& c) : counter(c) {
            counter.fetch_add(1, std::memory_order_acq_rel);
        }
        ~StreamGuard() {
            counter.fetch_sub(1, std::memory_order_acq_rel);
        }
    } guard(active_stream_clients_);

    const char* header =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n"
        "Cache-Control: no-cache\r\n"
        "Connection: close\r\n\r\n";
    if (!sendAll(fd, header, std::strlen(header))) return;

    while (running_.load(std::memory_order_acquire)) {
        std::vector<uint8_t> jpeg;
        {
            std::lock_guard<std::mutex> lock(frame_mutex_);
            if (!jpeg_frame_.empty())
                jpeg = jpeg_frame_;
        }

        if (jpeg.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }

        std::ostringstream part;
        part << "--frame\r\n"
             << "Content-Type: image/jpeg\r\n"
             << "Content-Length: " << jpeg.size() << "\r\n\r\n";
        std::string part_str = part.str();

        if (!sendAll(fd, part_str.data(), part_str.size())) break;
        if (!sendAll(fd, jpeg.data(), jpeg.size())) break;
        if (!sendAll(fd, "\r\n", 2)) break;

        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

void PreviewServer::handleClient(int fd) {
    char buf[2048] = {};
    ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) return;

    std::istringstream req_stream(std::string(buf, static_cast<size_t>(n)));
    std::string method, target;
    req_stream >> method >> target;

    if (method != "GET" && method != "HEAD") {
        sendHttpResponse(fd, 405, "Method Not Allowed", "text/plain", "GET only\n");
        return;
    }

    std::string path = target;
    auto qpos = path.find('?');
    if (qpos != std::string::npos)
        path = path.substr(0, qpos);

    if (path == "/" || path == "/index.html") {
        handleIndex(fd);
    } else if (path == "/stream") {
        handleStream(fd);
    } else if (path == "/play") {
        handlePlayPage(fd, extractQueryParam(target, "file"));
    } else if (path == "/download") {
        bool inline_video = (extractQueryParam(target, "inline") == "1");
        handleFileDownload(fd, extractQueryParam(target, "file"), inline_video);
    } else {
        sendHttpResponse(fd, 404, "Not Found", "text/plain", "Not Found\n");
    }
}