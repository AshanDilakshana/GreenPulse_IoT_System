#include "MqttManager.h"
#include <ArduinoJson.h>

// Static reference needed for PubSubClient C-style callback
static MqttManager* instance = nullptr;

static void globalMqttCallback(char* topic, byte* payload, unsigned int length) {
    if (instance != nullptr) {
        instance->onMessage(topic, payload, length);
    }
}

void MqttManager::onMessage(char* topic, byte* payload, unsigned int length) {
    String msg = "";
    for (unsigned int i = 0; i < length; i++) {
        msg += (char)payload[i];
    }

    Serial.printf("[MQTT] Message on [%s]: %s\n", topic, msg.c_str());

    StaticJsonDocument<1024> doc; // Increased size to handle larger response
    DeserializationError err = deserializeJson(doc, msg);
    if (err) {
        Serial.printf("[MQTT] JSON parse error: %s\n", err.c_str());
        return;
    }

    // Expected backend payload: {"pump_status": "ON", "smart_lamp_status": "ON", "indicator_color": "RED", ...}
    if (_actuator != nullptr) {
        if (doc.containsKey("indicator_color")) {
            const char* colorStr = doc["indicator_color"];
            _actuator->setIndicatorColor(colorStr);
        }
        if (doc.containsKey("pump_status")) {
            const char* pumpStatus = doc["pump_status"];
            int targetMoisture = 0;
            if (doc.containsKey("target_moisture")) {
                targetMoisture = doc["target_moisture"].as<int>();
            }
            _actuator->setPump(String(pumpStatus) == "ON", targetMoisture);
        }
        if (doc.containsKey("smart_lamp_status")) {
            const char* lampStatus = doc["smart_lamp_status"];
            _actuator->setLamp(String(lampStatus) == "ON");
        }
        if (doc.containsKey("dashboard_care_quote")) {
            const char* quote = doc["dashboard_care_quote"];
            Serial.printf("[MQTT] Care Quote: %s\n", quote);
        }
    }
}

MqttManager::MqttManager(const char* broker, int port, const char* clientId,
                         const char* rootCA, const char* cert, const char* privateKey,
                         const char* pubTopic, const char* subTopic)
    : _broker(broker), _port(port), _clientId(clientId),
      _pubTopic(pubTopic), _subTopic(subTopic),
      _mqttClient(_secureClient), _actuator(nullptr), _lastReconnectAttempt(0) {

    // Configure mutual TLS for AWS IoT Core
    _secureClient.setCACert(rootCA);
    _secureClient.setCertificate(cert);
    _secureClient.setPrivateKey(privateKey);
}

void MqttManager::begin(ActuatorManager* actuator) {
    _actuator = actuator;
    instance = this;

    _mqttClient.setServer(_broker, _port);
    _mqttClient.setCallback(globalMqttCallback);
    // Increase buffer size to 4096 to handle history sync JSON arrays
    _mqttClient.setBufferSize(4096);

    reconnect();
}

void MqttManager::reconnect() {
    Serial.printf("[MQTT] Connecting to AWS IoT Core (%s)...\n", _broker);
    
    // AWS IoT Core uses mTLS certificates - no username/password needed
    if (_mqttClient.connect(_clientId)) {
        Serial.println("[MQTT] Connected to AWS IoT Core!");
        _mqttClient.subscribe(_subTopic);
        Serial.printf("[MQTT] Subscribed to topic: %s\n", _subTopic);
    } else {
        Serial.printf("[MQTT] Connection failed, rc=%d. Will retry...\n", _mqttClient.state());
    }
}

void MqttManager::loop() {
    if (!_mqttClient.connected()) {
        unsigned long now = millis();
        if (now - _lastReconnectAttempt > 5000) {
            _lastReconnectAttempt = now;
            reconnect();
        }
    } else {
        _mqttClient.loop();
    }
}

bool MqttManager::isConnected() {
    return _mqttClient.connected();
}

bool MqttManager::publishSensors(const SensorData& data) {
    if (!_mqttClient.connected()) {
        return false;
    }

    StaticJsonDocument<256> doc;
    doc["temperature"] = round(data.temperature * 10.0) / 10.0;
    doc["humidity"] = round(data.humidity * 10.0) / 10.0;
    doc["soilMoisture"] = data.soilMoisture;
    doc["co2"] = data.co2;
    doc["light"] = data.light;

    char buffer[256];
    size_t len = serializeJson(doc, buffer);

    bool ok = _mqttClient.publish(_pubTopic, buffer);
    if (ok) {
        Serial.printf("[MQTT] Published to %s: %s\n", _pubTopic, buffer);
    } else {
        Serial.println("[MQTT] Failed to publish sensor data!");
    }
    return ok;
}

bool MqttManager::publishHistory(const String& jsonArray) {
    if (!_mqttClient.connected()) {
        return false;
    }

    bool ok = _mqttClient.publish("greenpulse/history", jsonArray.c_str());
    if (ok) {
        Serial.printf("[MQTT] Published offline history (%d bytes).\n", jsonArray.length());
    } else {
        Serial.println("[MQTT] Failed to publish offline history! (Maybe too large for buffer)");
    }
    return ok;
}
