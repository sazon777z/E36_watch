#include "wifi_portal.h"
#include "can_logger.h"
#include "portal_page.h"
#include <WiFi.h>
#include <WebServer.h>
#include <Update.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_heap_caps.h>

WifiPortal Portal;

// Подтверждение новой прошивки откладывается: ядро Arduino не помечает образ рабочим при старте,
// это делает update() после OTA_CONFIRM_UPTIME_MS стабильной работы (при включенном откате
// загрузчик вернул бы прошлую прошивку, если новая упадет раньше).
extern "C" bool verifyRollbackLater() {
    return true;
}

namespace {

WebServer* server = nullptr;
TaskHandle_t srvTask = nullptr;
volatile bool srvRun = false;
volatile bool active = false;
volatile uint32_t lastReqMs = 0;
char pass[12] = "";

volatile bool updating = false;
volatile bool updErr = false;
volatile bool updOk = false;
volatile uint32_t updBytes = 0;
volatile uint32_t restartAtMs = 0;
bool appConfirmed = false;

void touch() { lastReqMs = millis(); }

// Имя файла из запроса: только имя (без папок) из букв, цифр, '-', '_', '.' и с .mlg на конце
bool safeName(const String& n) {
    if (n.length() < 5 || n.length() > 39 || !n.endsWith(".mlg")) return false;
    for (size_t i = 0; i < n.length(); i++) {
        char c = n[i];
        if (!(isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.')) return false;
    }
    return n.indexOf("..") < 0;
}

const char* sdStr(SdState s) {
    switch (s) {
        case SdState::READY: return "READY";
        case SdState::FULL: return "FULL";
        case SdState::NO_CARD: return "NO_CARD";
        case SdState::ERROR: return "ERROR";
        default: return "OFF";
    }
}

void jsonEsc(String& out, const char* s) {
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') out += '\\';
        if ((unsigned char)*s >= 0x20) out += *s;
    }
}

void handleRoot() {
    touch();
    server->sendHeader("Cache-Control", "no-store");
    server->send(200, "text/html; charset=utf-8", PORTAL_PAGE);
}

void handleStatus() {
    touch();
    LoggerStatus s;
    Logger.getStatus(s);
    String j;
    j.reserve(256);
    j += "{\"fw\":\"" FW_VERSION "\",\"sd\":\"";
    j += sdStr(s.sd);
    j += "\",\"total\":"; j += s.totalMB;
    j += ",\"free\":"; j += s.freeMB;
    j += ",\"rec\":"; j += s.recording ? "true" : "false";
    j += ",\"evt\":"; j += s.eventFile ? "true" : "false";
    j += ",\"file\":\""; jsonEsc(j, s.fileName);
    j += "\",\"bytes\":"; j += s.fileBytes;
    j += ",\"rst\":"; j += s.ecuRestarts;
    j += ",\"sync\":"; j += s.syncLosses;
    j += ",\"events\":"; j += s.eventFiles;
    j += ",\"lost\":"; j += s.lostRecords;
    j += "}";
    server->sendHeader("Cache-Control", "no-store");
    server->send(200, "application/json", j);
}

void handleFiles() {
    touch();
    fs::FS* fsys = Logger.beginFsUse();
    if (!fsys) {
        server->send(200, "application/json", "[]");
        return;
    }
    String j = "[";
    fs::File dir = fsys->open(LOG_DIR);
    bool first = true;
    if (dir && dir.isDirectory()) {
        fs::File f = dir.openNextFile();
        while (f) {
            if (!f.isDirectory()) {
                const char* n = f.name();
                const char* slash = strrchr(n, '/');
                if (slash) n = slash + 1;
                size_t l = strlen(n);
                if (l > 4 && strcmp(n + l - 4, ".mlg") == 0) {
                    if (!first) j += ",";
                    first = false;
                    j += "{\"n\":\""; jsonEsc(j, n);
                    j += "\",\"s\":"; j += (uint32_t)f.size();
                    j += ",\"t\":"; j += (uint32_t)f.getLastWrite();
                    j += ",\"a\":"; j += Logger.isActiveFile(n) ? "true" : "false";
                    j += "}";
                }
            }
            f.close();
            f = dir.openNextFile();
            touch();
        }
    }
    if (dir) dir.close();
    Logger.endFsUse();
    j += "]";
    server->sendHeader("Cache-Control", "no-store");
    server->send(200, "application/json", j);
}

void handleDownload() {
    touch();
    String name = server->arg("f");
    if (!safeName(name)) {
        server->send(400, "text/plain", "bad name");
        return;
    }
    fs::FS* fsys = Logger.beginFsUse();
    if (!fsys) {
        server->send(503, "text/plain", "no card");
        return;
    }
    String path = String(LOG_DIR) + "/" + name;
    fs::File f = fsys->open(path, FILE_READ);
    if (!f) {
        Logger.endFsUse();
        server->send(404, "text/plain", "not found");
        return;
    }
    size_t size = f.size();
    server->setContentLength(size);
    server->sendHeader("Content-Disposition", String("attachment; filename=\"") + name + "\"");
    server->sendHeader("Cache-Control", "no-store");
    server->send(200, "application/octet-stream", "");

    const size_t CH = 8192;
    uint8_t* buf = (uint8_t*)heap_caps_malloc(CH, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = (uint8_t*)malloc(CH);
    if (buf) {
        NetworkClient& client = server->client();
        size_t left = size;
        while (left > 0 && client.connected()) {
            size_t n = f.read(buf, left < CH ? left : CH);
            if (n == 0) break;
            if (client.write(buf, n) != n) break;
            left -= n;
            touch();
        }
        free(buf);
    }
    f.close();
    Logger.endFsUse();
}

void handleDelete() {
    touch();
    String name = server->arg("f");
    if (!safeName(name) || Logger.isActiveFile(name.c_str())) {
        server->send(400, "text/plain", "bad name");
        return;
    }
    fs::FS* fsys = Logger.beginFsUse();
    if (!fsys) {
        server->send(503, "text/plain", "no card");
        return;
    }
    bool ok = fsys->remove(String(LOG_DIR) + "/" + name);
    Logger.endFsUse();
    server->send(ok ? 200 : 404, "text/plain", ok ? "OK" : "not found");
}

void handleUpload() {
    HTTPUpload& up = server->upload();
    touch();
    if (up.status == UPLOAD_FILE_START) {
        updErr = false;
        updOk = false;
        updBytes = 0;
        updating = true;
        Serial.printf("[OTA] Прием прошивки по Wi-Fi: %s\n", up.filename.c_str());
        if (!up.filename.endsWith(".bin") || up.filename.indexOf("merged") >= 0) {
            updErr = true;
            return;
        }
        if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) updErr = true;
    } else if (up.status == UPLOAD_FILE_WRITE) {
        if (!updErr && Update.write(up.buf, up.currentSize) != up.currentSize) updErr = true;
        updBytes += up.currentSize;
    } else if (up.status == UPLOAD_FILE_END) {
        if (!updErr) {
            // end() проверяет заголовок образа и SHA-256, затем делает раздел загрузочным
            if (Update.end(true)) updOk = true;
            else updErr = true;
        } else {
            Update.abort();
        }
    } else if (up.status == UPLOAD_FILE_ABORTED) {
        Update.abort();
        updErr = true;
    }
}

void handleUpdateDone() {
    touch();
    if (updOk && !updErr) {
        Serial.printf("[OTA] Прошивка принята (%lu байт) и проверена. Перезагрузка...\n", (unsigned long)updBytes);
        server->send(200, "text/plain", "OK");
        restartAtMs = millis() + 1500;
        if (restartAtMs == 0) restartAtMs = 1;
    } else {
        String msg = String("ERR ") + Update.errorString();
        Serial.printf("[OTA ERROR] %s\n", msg.c_str());
        server->send(500, "text/plain; charset=utf-8", msg);
        updating = false;
    }
}

void serverTask(void*) {
    while (srvRun) {
        server->handleClient();
        vTaskDelay(1);
    }
    srvTask = nullptr;
    vTaskDelete(nullptr);
}

}  // namespace

// =============================================================================
void WifiPortal::init() {
    Preferences prefs;
    if (prefs.begin("e36_wifi", false)) {
        String p = prefs.getString("pass", "");
        if (p.length() != 8) {
            char b[9];
            for (int i = 0; i < 8; i++) b[i] = '0' + (char)(esp_random() % 10);
            b[8] = '\0';
            p = b;
            prefs.putString("pass", p);
        }
        strncpy(pass, p.c_str(), sizeof(pass) - 1);
        prefs.end();
    }
    if (strlen(pass) != 8) strcpy(pass, "e36watch");
}

const char* WifiPortal::password() const { return pass; }
bool WifiPortal::isActive() const { return active; }
bool WifiPortal::isUpdating() const { return updating; }
uint32_t WifiPortal::updateBytes() const { return updBytes; }

uint8_t WifiPortal::clientCount() const {
    return active ? (uint8_t)WiFi.softAPgetStationNum() : 0;
}

void WifiPortal::start() {
    if (active) return;
    WiFi.persistent(false);
    if (!WiFi.mode(WIFI_AP)) {
        Serial.println("[WIFI] Не удалось включить Wi-Fi.");
        return;
    }
    WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
    if (!WiFi.softAP(WIFI_AP_SSID, pass, WIFI_AP_CHANNEL, 0, 2)) {
        Serial.println("[WIFI] Не удалось запустить точку доступа.");
        WiFi.mode(WIFI_OFF);
        return;
    }
    server = new WebServer(80);
    server->on("/", HTTP_GET, handleRoot);
    server->on("/api/status", HTTP_GET, handleStatus);
    server->on("/api/files", HTTP_GET, handleFiles);
    server->on("/dl", HTTP_GET, handleDownload);
    server->on("/del", HTTP_POST, handleDelete);
    server->on("/update", HTTP_POST, handleUpdateDone, handleUpload);
    server->onNotFound([]() {
        touch();
        server->sendHeader("Location", "/");
        server->send(302, "text/plain", "");
    });
    server->begin();
    srvRun = true;
    touch();
    if (xTaskCreatePinnedToCore(serverTask, "web", 8192, nullptr, 2, &srvTask, 0) != pdPASS) {
        srvRun = false;
        server->stop();
        delete server;
        server = nullptr;
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_OFF);
        Serial.println("[WIFI] Нет памяти для веб-сервера.");
        return;
    }
    active = true;
    Serial.printf("[WIFI] Точка доступа %s включена, http://192.168.4.1 (свободно внутр. %u)\n",
                  WIFI_AP_SSID, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

void WifiPortal::stop() {
    if (!active) return;
    if (updating && !updErr && !updOk) {
        Update.abort();
    }
    srvRun = false;
    for (int i = 0; i < 200 && srvTask; i++) delay(10);
    if (server) {
        server->stop();
        delete server;
        server = nullptr;
    }
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_OFF);
    active = false;
    updating = false;
    Serial.println("[WIFI] Точка доступа выключена.");
}

bool WifiPortal::toggle() {
    if (active) stop();
    else start();
    return active;
}

void WifiPortal::update() {
    uint32_t now = millis();

    if (restartAtMs != 0 && (int32_t)(now - restartAtMs) >= 0) {
        Logger.shutdown();   // дописать и закрыть лог
        delay(100);
        ESP.restart();
    }

    if (active && !updating && clientCount() == 0 && now - lastReqMs > WIFI_IDLE_OFF_MS) {
        Serial.println("[WIFI] Нет запросов - выключаю точку доступа.");
        stop();
    }

    if (!appConfirmed && now >= OTA_CONFIRM_UPTIME_MS) {
        appConfirmed = true;
        esp_ota_img_states_t state;
        const esp_partition_t* running = esp_ota_get_running_partition();
        if (running && esp_ota_get_state_partition(running, &state) == ESP_OK &&
            state == ESP_OTA_IMG_PENDING_VERIFY) {
            esp_ota_mark_app_valid_cancel_rollback();
            Serial.println("[OTA] Новая прошивка подтверждена как рабочая (откат отменен).");
        }
    }
}
