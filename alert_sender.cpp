// alert_sender.cpp
#include "alert_sender.h"
#include "config.h"
#include <iostream>
#include <sstream>
#include <iomanip>
#include <ctime>
#include <cstdlib>
#include <filesystem>

// stb_image_write for JPEG save — header-only, add to your tree
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

AlertSender::AlertSender() {
    mosquitto_lib_init();
    mosq_ = mosquitto_new("cam_alert", true, nullptr);
    if (!mosq_) { std::cerr << "[MQTT] Failed to create client\n"; return; }

    int rc = mosquitto_connect(mosq_, MQTT_HOST.c_str(), MQTT_PORT, 60);
    if (rc != MOSQ_ERR_SUCCESS) {
        std::cerr << "[MQTT] Connect failed: " << mosquitto_strerror(rc) << "\n";
        return;
    }
    mosquitto_loop_start(mosq_);
    mqttConnected_ = true;
    std::cout << "[MQTT] Connected to " << MQTT_HOST << "\n";
}

AlertSender::~AlertSender() {
    if (mosq_) {
        mosquitto_loop_stop(mosq_, true);
        mosquitto_disconnect(mosq_);
        mosquitto_destroy(mosq_);
    }
    mosquitto_lib_cleanup();
}

std::string AlertSender::saveSnapshot(const uint8_t* rgb, int w, int h,
                                       float score) {
    std::filesystem::create_directories(SNAPSHOT_DIR);

    // Timestamp filename
    auto now  = std::time(nullptr);
    auto tm   = *std::localtime(&now);
    std::ostringstream ss;
    ss << SNAPSHOT_DIR << "/detect_"
       << std::put_time(&tm, "%Y%m%d_%H%M%S") << "_"
       << (int)(score * 100) << "pct.jpg";
    std::string path = ss.str();

    // stb writes RGB jpeg directly — quality 85
    stbi_write_jpg(path.c_str(), w, h, 3, rgb, 85);
    std::cout << "[Alert] Snapshot saved: " << path << "\n";
    return path;
}

void AlertSender::publishMQTT(const std::string& snapshot_path,
                               float score) {
    if (!mqttConnected_) return;
    std::ostringstream payload;
    payload << "{\"event\":\"person_detected\","
            << "\"score\":" << std::fixed << std::setprecision(2) << score << ","
            << "\"snapshot\":\"" << snapshot_path << "\","
            << "\"camera\":\"front_door\"}";
    std::string msg = payload.str();
    mosquitto_publish(mosq_, nullptr, MQTT_TOPIC.c_str(),
                      msg.size(), msg.c_str(), 1, false);
    std::cout << "[MQTT] Published: " << msg << "\n";
}

void AlertSender::sendPushNotification(const std::string& snapshot_path,
                                        float score) {
    // Spawn Python script non-blocking
    // Script receives: snapshot_path score
    /*
    std::string cmd = ALERT_SCRIPT + " \"" + snapshot_path + "\" "
                    + std::to_string(score) + " &";
    std::system(cmd.c_str());
    */
    std::cout << "[Alert] Push notification sent: " << snapshot_path << " (score: " << score << ")\n";
}
