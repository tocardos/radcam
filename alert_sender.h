// alert_sender.h
#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include <mosquitto.h>

class AlertSender {
public:
    AlertSender();
    ~AlertSender();

    // Save JPEG snapshot and call Python alert script
    // Returns path of saved snapshot
    std::string saveSnapshot(const uint8_t* rgb, int w, int h,
                             float score);

    // Publish MQTT detection event with snapshot path
    void publishMQTT(const std::string& snapshot_path, float score);

    // Spawn Python push notification script in background
    void sendPushNotification(const std::string& snapshot_path,
                              float score);

private:
    bool mqttConnected_ = false;
    mosquitto* mosq_    = nullptr;
};
