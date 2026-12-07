
/**
 * Created by K. Suwatchai (Mobizt)
 *
 * Email: suwatchai@outlook.com
 *
 * Github: https://github.com/mobizt
 *
 * Copyright (c) 2023 mobizt
 *
 */

// This example shows how to append new values to spreadsheet.

// BASELINE: gateway_v1 behaviour with only the secrets moved to secrets.h.
// Use it to roll a board back if the full version misbehaves. Not tested on hardware.
#include <Arduino.h>
#include "secrets.h"
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <time.h>
#include "capture.cpp"

#include <ESP_Google_Sheet_Client.h>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

// For SD/SD_MMC mounting helper
#include <GS_SDHelper.h>

#define QUEUE_CAPACITY 500
#define UPLOAD_LIMIT 50


#define GATEWAY_ID_PREFIX "gw-"


// ap configs


IPAddress apIP(192, 168, 4, 1);
IPAddress apGateway(192, 168, 4, 1);
IPAddress apSubnet(255, 255, 255, 0);

// For how to create Service Account and how to use the library, go to https://github.com/mobizt/ESP-Google-Sheet-Client


// Service Account's client email


// Service Account's private key
const char PRIVATE_KEY[] PROGMEM = PRIVATE_KEY_PEM;

const char spreadsheetId[] = SPREADSHEET_ID;

unsigned long ms = 0;

// NTP Server configuration
const char* ntpServer = "pool.ntp.org";
const long gmtOffset_sec = 0;       // Adjust based on your timezone (e.g., 25200 for UTC+7)
const int daylightOffset_sec = 0;

#pragma pack(push, 1)
struct TelemetryRecord {
    uint32_t timestamp;       // NTP Epoch time at gateway reception
    char node_id[16];         // Null-terminated node identifier
    int8_t node_rssi;         // Node-to-gateway link RSSI
    float temperature;        // Unpacked metric 1
    float humidity;           // Unpacked metric 2
    float distance;
};
#pragma pack(pop)

QueueHandle_t telemetryQueue;

unsigned long lastBatchUploadTime = 0;
const unsigned long batchIntervalMs = 60000;

WebServer gwServer(8080);

GatewaySnapshot::Config snapCfg = {
    CLIENT_EMAIL,
    PRIVATE_KEY,
    nullptr,
    "192.168.4.2", // Camera IP on gateway SoftAP
    8080,          // Camera HTTP port
    DRIVE_FOLDER_ID             // Optional Drive folder ID
};

GatewaySnapshot snapshotMgr(snapCfg);

const char *getDeviceId();

// In setup():
void setupGatewaySnapshot() {
    snapCfg.deviceId = getDeviceId();
    snapshotMgr.attachRoutes(gwServer, "/upload", "/trigger-snapshot");
    gwServer.begin();
}

struct BackendCommands {
    bool hasCommand = false;
    float targetX = 0.0f;
    bool shouldCapture = false;
};

unsigned long lastBackendPollTime = 0;
const unsigned long backendPollIntervalMs = 5000;

void pollBackendCommands(struct BackendCommands &result) {
    if (strlen(BACKEND_URL) == 0 || WiFi.status() != WL_CONNECTED) {
        return;
    }

    WiFiClientSecure client;
    client.setInsecure();

    HTTPClient https;
    https.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
    https.setTimeout(8000);

    String url = String(BACKEND_URL) + "?action=poll_all&device_id=" + getDeviceId();
    if (!https.begin(client, url)) {
        Serial.println("[POLL] HTTPS begin failed");
        return;
    }

    int httpCode = https.GET();
    if (httpCode != 200) {
        Serial.printf("[POLL] HTTP error: %d\n", httpCode);
        https.end();
        return;
    }

    String payload = https.getString();
    https.end();

    FirebaseJson json;
    FirebaseJsonData data;
    json.setJsonData(payload);

    if (json.get(data, "has_command") && data.boolValue) {
        result.hasCommand = true;
        if (json.get(data, "x")) {
            result.targetX = data.floatValue;
        }
    }

    if (json.get(data, "should_capture") && data.boolValue) {
        result.shouldCapture = true;
    }
}

// In loop():
void pollGatewaySnapshot() {
    gwServer.handleClient();

    // upload a picture
    if (snapshotMgr.hasFrame()) {
        bool uploaded = snapshotMgr.uploadToDrive();
        Serial.printf("[SNAP] Drive upload %s (%u bytes)\n",
                      uploaded ? "OK" : "FAILED",
                      static_cast<unsigned>(snapshotMgr.frameSize()));
        snapshotMgr.release();
    }

    // 2. Periodically poll backend for both movement and snapshot commands
    if (millis() - lastBackendPollTime >= backendPollIntervalMs) {
        lastBackendPollTime = millis();

        BackendCommands cmds;
        pollBackendCommands(cmds);

        if (cmds.hasCommand) {
            Serial.printf("[CMD] Received move command -> target x = %.2f\n", cmds.targetX);
            // TODO: Forward targetX to motor controller / ESP-NOW node
            // e.g., sendMoveCommand(cmds.targetX);
        }

        if (cmds.shouldCapture) {
            Serial.println("[SNAP] Backend requested snapshot -> triggering camera...");
            bool triggered = snapshotMgr.triggerCamera();
            Serial.printf("[SNAP] Camera trigger %s\n", triggered ? "OK" : "FAILED");
        }
    }
}

void tokenStatusCallback(TokenInfo info);

void setupQueue() {
    telemetryQueue = xQueueCreate(QUEUE_CAPACITY, sizeof(TelemetryRecord));
    if (telemetryQueue == NULL) {
        Serial.println("[Error] Failed to create telemetry queue!");
    }
}

void getFormattedTimeStr(uint32_t epoch, char* buf, size_t maxLen) {
    time_t rawtime = (time_t)epoch;
    struct tm * ti = localtime(&rawtime);
    strftime(buf, maxLen, "%Y-%m-%d %H:%M:%S", ti);
}

void setupWifi(){
    WiFi.mode(WIFI_AP_STA);
    WiFi.setAutoReconnect(true);

    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    Serial.print("Connecting to Wi-Fi");
    unsigned long ms = millis();
    while (WiFi.status() != WL_CONNECTED)
    {
        Serial.print(".");
        delay(300);
    }
    Serial.println();
    Serial.print("Connected with IP: ");
    Serial.println(WiFi.localIP());
    uint8_t primaryChan = WiFi.channel();
    Serial.printf("Locked Wi-Fi Channel: %d\n", primaryChan);
    Serial.println();
    
    WiFi.softAPConfig(apIP, apGateway, apSubnet);
    bool apOk = WiFi.softAP(AP_SSID, AP_PASSWORD, primaryChan, 0 /* hidden=false */, 4 /* max_conn */);
    if (apOk) {
        Serial.print("SoftAP started! AP IP: ");
        Serial.println(WiFi.softAPIP());
    } else {
        Serial.println("[Error] Failed to start SoftAP!");
    }
    Serial.println();
}

void setupTimeSync() {
    configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);
    Serial.print("Synchronizing time");
    while (time(nullptr) < 1000000000l) {
        Serial.print(".");
        delay(500);
    }
    Serial.println("\nTime synchronized successfully.");
}

void onDataRecv(const uint8_t *mac_addr, const uint8_t *incomingData, int len);

void setupESPNow(){
    if (esp_now_init() != ESP_OK) {
        Serial.println("ESP-NOW init failed");
        return;
    }
    esp_now_register_recv_cb(onDataRecv);
}

static char gateway_id[sizeof(GATEWAY_ID_PREFIX) + 12];

const char *getDeviceId() {
    static bool initialized = false;
    if (initialized) {
        return gateway_id;
    }

    uint8_t baseMac[6];
    esp_err_t ret = esp_wifi_get_mac(WIFI_IF_STA, baseMac);
    if (ret == ESP_OK) {
        snprintf(
            gateway_id,
            sizeof(gateway_id),
            "%s%02x%02x%02x%02x%02x%02x",
            GATEWAY_ID_PREFIX,
            baseMac[0], baseMac[1], baseMac[2],
            baseMac[3], baseMac[4], baseMac[5]
        );
        initialized = true;
        Serial.printf("Gateway ID: %s\n", gateway_id);
    } else {
        gateway_id[0] = '\0';
        Serial.println("Failed to read MAC address");
    }

    return gateway_id;
}

void addTelemetryRow(FirebaseJson &valueRange, int rowIndex, const TelemetryRecord &record, int gateway_rssi) {
    char path[32];
    char timeStr[25];
    getFormattedTimeStr(record.timestamp, timeStr, sizeof(timeStr));

    // Construct raw JSON backup string
    char rawJson[256];
    snprintf(rawJson, sizeof(rawJson), 
        "{\"gw\":\"%s\",\"node\":\"%s\",\"gw_rssi\":%d,\"node_rssi\":%d,\"t\":%.1f,\"h\":%.1f,\"d\":%.1f}",
        getDeviceId(), record.node_id, gateway_rssi, record.node_rssi, record.temperature, record.humidity, record.distance
    );

    // Lambda or utility to avoid repetitive snprintf paths
    auto setField = [&](int col, const char* val) {
        snprintf(path, sizeof(path), "values/[%d]/[%d]", rowIndex, col);
        valueRange.set(path, val);
    };
    
    auto setFieldNum = [&](int col, double val) {
        snprintf(path, sizeof(path), "values/[%d]/[%d]", rowIndex, col);
        valueRange.set(path, val);
    };

    // Map fields directly to columns A through I
    setField(0, timeStr);            // A: timestamp
    setField(1, getDeviceId());  // B: gateway_device_id
    setField(2, record.node_id);     // C: sensor_device_id
    setFieldNum(3, gateway_rssi);  // D: gateway_rssi
    setFieldNum(4, record.node_rssi);// E: sensor_rssi
    setFieldNum(5, 0);               // F: gateway_temp (unused placeholder)
    setFieldNum(6, 0);               // G: sensor_temp (unused placeholder)
    setFieldNum(7, 0);               // H: gateway_battery (unused placeholder)
    setFieldNum(8, 0);               // I: sensor_battery (unused placeholder)
    setField(9, rawJson);            // J: raw_data
}

void onDataRecv(const uint8_t *mac_addr, const uint8_t *incomingData, int len) {
    if (len != sizeof(TelemetryRecord) || incomingData == nullptr) {
        return;
        Serial.println("Dropped Packet");
    }

    Serial.println("Recieved Packet");

    TelemetryRecord rec;
    memcpy(&rec, incomingData, sizeof(rec));
    rec.timestamp = (uint32_t)time(nullptr);

    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    xQueueSendFromISR(telemetryQueue, &rec, &xHigherPriorityTaskWoken);
    if (xHigherPriorityTaskWoken) {
        portYIELD_FROM_ISR();
    }
}

float RSSI = 0;

int getRSSI(){
    wifi_ap_record_t wifidata;
    if (esp_wifi_sta_get_ap_info(&wifidata)==0){
        printf("rssi:%d\r\n", wifidata.rssi);
        RSSI=wifidata.rssi;
        return RSSI;
    }
    return 1;
}

void setup()
{
    Serial.begin(115200);
    Serial.println();
    Serial.println();

    setupQueue();
    setupWifi();
    setupESPNow();
    setupTimeSync();

    setupGatewaySnapshot();

    GSheet.printf("ESP Google Sheet Client v%s\n\n", ESP_GOOGLE_SHEET_CLIENT_VERSION);
    GSheet.setTokenCallback(tokenStatusCallback);
    GSheet.setPrerefreshSeconds(10 * 60);
    GSheet.begin(CLIENT_EMAIL, PROJECT_ID, PRIVATE_KEY);

    // Or begin with the Service Account JSON file
    // GSheet.begin("path/to/serviceaccount/json/file", esp_google_sheet_file_storage_type_flash /* or esp_google_sheet_file_storage_type_sd */);
}

void loop()
{
    // Call ready() repeatedly in loop for authentication checking and processing
    bool ready = GSheet.ready();

    if (ready && millis() - lastBatchUploadTime > batchIntervalMs)
    {
        lastBatchUploadTime = millis(); // non blocking delay :>

        FirebaseJson response;
        FirebaseJson valueRange;

        int gateway_rssi = getRSSI();

        TelemetryRecord record;
        int rowIndex = 0;

        while (xQueueReceive(telemetryQueue, &record, 0) == pdPASS) {
            addTelemetryRow(valueRange, rowIndex, record, gateway_rssi);
    
            rowIndex++;
            if (rowIndex >= UPLOAD_LIMIT) break; 
        }

        // For Google Sheet API ref doc, go to https://developers.google.com/sheets/api/reference/rest/v4/spreadsheets.values/append
        if (rowIndex > 0) {
            bool success = GSheet.values.append(&response, spreadsheetId, "RawSensors!A2", &valueRange);
            if (success)
                response.toString(Serial, true);
            else
                Serial.println(GSheet.errorReason());
            Serial.println();
            Serial.println(ESP.getFreeHeap());
        }
    }

    pollGatewaySnapshot();
}

void tokenStatusCallback(TokenInfo info)
{
    if (info.status == token_status_error)
    {
        GSheet.printf("Token info: type = %s, status = %s\n", GSheet.getTokenType(info).c_str(), GSheet.getTokenStatus(info).c_str());
        GSheet.printf("Token error: %s\n", GSheet.getTokenError(info).c_str());
    }
    else
    {
        GSheet.printf("Token info: type = %s, status = %s\n", GSheet.getTokenType(info).c_str(), GSheet.getTokenStatus(info).c_str());
    }
}