#include "can_logger.h"
#include "ms2_log_fields.h"
#include "gps_driver.h"
#include "trip_computer.h"
#include "time_keeper.h"
#include "can_driver.h"
#include <SD_MMC.h>
#include <SD.h>
#include <SPI.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>

CanLogger Logger;

namespace {

// ---------------------------------------------------------------------------
// Запись: [Time F32][поля CAN][скорость GPS U16][широта S32][долгота S32][спутники U08]
//         [расход U16][флаги U08]
// ---------------------------------------------------------------------------
const int EXTRA_FIELDS = 6;
const int EXTRA_BYTES  = 2 + 4 + 4 + 1 + 2 + 1;
const int DATA_BYTES   = MS2_LOG_FIELD_BYTES + EXTRA_BYTES;  // без Time
const int REC_BYTES    = 4 + DATA_BYTES;                      // с Time
const int FIELD_COUNT  = 1 + MS2_LOG_FIELD_COUNT + EXTRA_FIELDS;
const int FIELD_DESC   = 89;                                  // байт на описание поля (MLG v2)
const int BLOCK_BYTES  = 4 + REC_BYTES + 1;                   // тип, счетчик, время, запись, CRC
const int MARKER_BYTES = 4 + 50;
const uint32_t RING_MARGIN = LOG_RATE_HZ;                     // 1 с запаса до перезаписи

struct Slot {
    uint32_t ms;
    uint8_t data[DATA_BYTES];
};

Slot* ring = nullptr;
uint32_t ringCap = 0;
volatile uint32_t headSeq = 0;        // записи 0..headSeq-1 готовы

uint8_t grp[MS2_MAX_GROUP + 1][8];    // последние данные каждой группы

// Обнаружение событий (только задача loop)
bool secLValid = false;
uint16_t lastSecL = 0;
uint32_t lastG0Ms = 0;
bool syncValid = false;
uint8_t lastSync = 0;
volatile bool simPending = false;
char simText[48];

// Команды задаче записи
// CMD_REC_START: начать с данных за LOG_PREROLL_S до seq; CMD_REC_AUTO: начать ровно с seq
enum : uint8_t { CMD_REC_START = 1, CMD_REC_STOP, CMD_EVENT, CMD_MARK, CMD_SHUTDOWN, CMD_REC_AUTO };
struct CmdMsg {
    uint8_t cmd;
    uint32_t seq;
    char text[50];
};
QueueHandle_t cmdQ = nullptr;
SemaphoreHandle_t shutdownDone = nullptr;
bool writerStarted = false;
volatile bool recWanted = false;

// Состояние для экрана и страницы
LoggerStatus st;
portMUX_TYPE stMux = portMUX_INITIALIZER_UNLOCKED;
volatile int fsUsers = 0;
volatile bool mounted = false;
volatile bool busyFlag = false;

// Состояние задачи записи (только она)
fs::FS* fsp = nullptr;
fs::File file;
bool fileOpen = false;
bool recording = false;
bool eventCapture = false;
uint32_t writeSeq = 0;
uint32_t fileT0 = 0;
bool fileT0Set = false;
uint32_t eventEndMs = 0;
uint8_t blockCounter = 0;
uint32_t fileBytes = 0;
uint32_t fileStartMs = 0;
uint32_t lastFlushMs = 0;
uint32_t lastMountTryMs = 0;
uint32_t lastFreeMs = 0;
uint32_t lostRecords = 0;
bool writeError = false;
// После ошибки карты: продолжить в новом файле после переподключения (0 - нет, 1 - запись, 2 - событие)
uint8_t resumeKind = 0;

// Автозапись по зажиганию (только задача loop): зажигание включено, пока идут пакеты CAN
bool ignOn = false;
uint32_t ignOnSinceMs = 0;
uint32_t ignStartSeq = 0;             // первая запись после включения зажигания
volatile bool autoRec = false;        // текущая запись включена автоматически
bool autoSuppressed = false;          // остановили вручную при включенном зажигании
uint32_t lastAutoTryMs = 0;

struct Marker {
    uint32_t seq;
    char text[50];
};
const int MAX_MARKERS = 8;
Marker markers[MAX_MARKERS];
int markerCount = 0;

const size_t WBUF_SIZE = 16 * 1024;
uint8_t* wbuf = nullptr;
size_t wfill = 0;

// ---------------------------------------------------------------------------
inline uint16_t be16(const uint8_t* p) { return ((uint16_t)p[0] << 8) | p[1]; }
inline void putBe16(uint8_t* p, uint16_t v) { p[0] = v >> 8; p[1] = v; }
inline void putBe32(uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
inline void putBeF(uint8_t* p, float f) { uint32_t u; memcpy(&u, &f, 4); putBe32(p, u); }

void setStatus(void (*fn)(LoggerStatus&)) {
    portENTER_CRITICAL(&stMux);
    fn(st);
    portEXIT_CRITICAL(&stMux);
}

void sendCmd(uint8_t cmd, uint32_t seq, const char* text) {
    if (!cmdQ) return;
    CmdMsg m;
    m.cmd = cmd;
    m.seq = seq;
    strncpy(m.text, text ? text : "", sizeof(m.text) - 1);
    m.text[sizeof(m.text) - 1] = '\0';
    xQueueSend(cmdQ, &m, 0);
}

// ---------------------------------------------------------------------------
// Карта
// ---------------------------------------------------------------------------
uint64_t fsTotal() {
#if SD_BUS_MODE == 1
    return SD_MMC.totalBytes();
#else
    return SD.totalBytes();
#endif
}

uint64_t fsUsed() {
#if SD_BUS_MODE == 1
    return SD_MMC.usedBytes();
#else
    return SD.usedBytes();
#endif
}

void refreshFree() {
    if (!mounted) return;
    uint64_t total = fsTotal();
    uint64_t used = fsUsed();
    uint32_t tMB = (uint32_t)(total / (1024ULL * 1024ULL));
    uint32_t fMB = (uint32_t)((total > used ? total - used : 0) / (1024ULL * 1024ULL));
    portENTER_CRITICAL(&stMux);
    st.totalMB = tMB;
    st.freeMB = fMB;
    if (st.sd == SdState::READY || st.sd == SdState::FULL) {
        st.sd = (fMB < LOG_MIN_FREE_MB) ? SdState::FULL : SdState::READY;
    }
    portEXIT_CRITICAL(&stMux);
    lastFreeMs = millis();
}

void unmountCard() {
    if (!mounted) return;
#if SD_BUS_MODE == 1
    SD_MMC.end();
#else
    SD.end();
#endif
    mounted = false;
    fsp = nullptr;
}

volatile bool forceMount = false;   // команда 'f': попробовать сейчас и напечатать результат
bool lastMountOk = true;            // для печати только при смене результата

bool mountCard() {
#if SD_ENABLED
    lastMountTryMs = millis();
    bool ok;
    bool verbose = forceMount || lastMountOk;
    uint32_t usedKHz = SD_FREQ_KHZ;
#if SD_BUS_MODE == 1
    SD_MMC.setPins(PIN_SD_CLK, PIN_SD_CMD, PIN_SD_D0);
    ok = SD_MMC.begin("/sdcard", true, false, SD_FREQ_KHZ, 4);
    if (ok && SD_MMC.cardType() == CARD_NONE) {
        SD_MMC.end();
        ok = false;
    }
    if (ok) fsp = &SD_MMC;
#else
    static SPIClass sdSpi(HSPI);
    static bool spiStarted = false;
    if (!spiStarted) {
        sdSpi.begin(PIN_SD_CLK, PIN_SD_D0, PIN_SD_CMD, PIN_SD_CS);
        spiStarted = true;
    }
    // Сначала рабочая частота, при неудаче - 4 МГц (длинные провода, слабый контакт)
    const uint32_t freqs[2] = { (uint32_t)SD_FREQ_KHZ, 4000 };
    ok = false;
    for (int i = 0; i < 2 && !ok; i++) {
        usedKHz = freqs[i];
        ok = SD.begin(PIN_SD_CS, sdSpi, usedKHz * 1000UL, "/sd", 4);
        if (ok && SD.cardType() == CARD_NONE) {
            SD.end();
            ok = false;
        }
        if (!ok) SD.end();
    }
    if (ok) fsp = &SD;
#endif
    if (!ok) {
        if (verbose) {
#if SD_BUS_MODE == 1
            Serial.printf("[LOG] Карта не найдена (SDMMC 1 бит: CLK %d, CMD %d, D0 %d). Повтор каждые 15 с.\n",
                          PIN_SD_CLK, PIN_SD_CMD, PIN_SD_D0);
#else
            Serial.printf("[LOG] Карта не найдена (SPI: SCK %d, MOSI %d, MISO %d, CS %d; %lu и 4000 кГц). "
                          "Повтор каждые 15 с.\n", PIN_SD_CLK, PIN_SD_CMD, PIN_SD_D0, PIN_SD_CS,
                          (unsigned long)SD_FREQ_KHZ);
#endif
        }
        forceMount = false;
        lastMountOk = false;
        setStatus([](LoggerStatus& s) { s.sd = SdState::NO_CARD; s.totalMB = 0; s.freeMB = 0; });
        return false;
    }
    lastMountOk = true;
    forceMount = false;
    {
#if SD_BUS_MODE == 1
        uint8_t ct = SD_MMC.cardType();
#else
        uint8_t ct = SD.cardType();
#endif
        Serial.printf("[LOG] Карта найдена: тип %s, %lu кГц\n",
                      ct == CARD_SDHC ? "SDHC/SDXC" : (ct == CARD_SD ? "SD" : (ct == CARD_MMC ? "MMC" : "?")),
                      (unsigned long)usedKHz);
    }
    mounted = true;
    writeError = false;
    if (!fsp->exists(LOG_DIR)) fsp->mkdir(LOG_DIR);
    setStatus([](LoggerStatus& s) { s.sd = SdState::READY; });
    refreshFree();
    Serial.printf("[LOG] Карта подключена: %lu МБ, свободно %lu МБ\n",
                  (unsigned long)st.totalMB, (unsigned long)st.freeMB);
    return true;
#else
    return false;
#endif
}

// ---------------------------------------------------------------------------
// Формат MLG v2
// ---------------------------------------------------------------------------
void putField(uint8_t* p, uint8_t type, const char* name, const char* units,
              float scale, float transform, int8_t digits, const char* category) {
    memset(p, 0, FIELD_DESC);
    p[0] = type;
    strncpy((char*)p + 1, name, 33);
    strncpy((char*)p + 35, units, 9);
    p[45] = 0;                       // стиль отображения: число
    putBeF(p + 46, scale);
    putBeF(p + 50, transform);
    p[54] = (uint8_t)digits;
    strncpy((char*)p + 55, category, 33);
}

bool writeRaw(const uint8_t* p, size_t n) {
    size_t done = file.write(p, n);
    if (done < n) {
        // Карта иногда отвечает ошибкой на большой порции: одна повторная попытка остатка
        vTaskDelay(pdMS_TO_TICKS(20));
        done += file.write(p + done, n - done);
    }
    fileBytes += done;
    if (done != n) {
        writeError = true;
        return false;
    }
    return true;
}

bool flushBuf() {
    if (wfill == 0) return true;
    bool ok = writeRaw(wbuf, wfill);
    wfill = 0;
    return ok;
}

bool writeHeader() {
    char info[160];
    snprintf(info, sizeof(info), "E36_watch v%s: MegaSquirt 2 CAN realtime broadcast %d Hz, GPS dashboard",
             FW_VERSION, LOG_RATE_HZ);
    size_t infoLen = strlen(info) + 1;
    size_t fieldsBytes = (size_t)FIELD_COUNT * FIELD_DESC;
    uint32_t infoStart = 24 + fieldsBytes;
    uint32_t dataBegin = infoStart + infoLen;
    size_t total = dataBegin;
    uint8_t* h = (uint8_t*)heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!h) h = (uint8_t*)malloc(total);
    if (!h) return false;
    memset(h, 0, total);

    memcpy(h, "MLVLG", 5);
    putBe16(h + 6, 2);
    // Время начала - Unix UTC (системные часы хранят местное время)
    uint32_t unixUtc = 0;
    if (Time.isTimeSynced()) unixUtc = (uint32_t)(time(nullptr) - (time_t)Time.getTimezoneOffset() * 3600);
    putBe32(h + 8, unixUtc);
    putBe32(h + 12, infoStart);
    putBe32(h + 16, dataBegin);
    putBe16(h + 20, REC_BYTES);
    putBe16(h + 22, FIELD_COUNT);

    uint8_t* p = h + 24;
    putField(p, MLG_F32, "Time", "s", 1.0f, 0.0f, 3, "Dash"); p += FIELD_DESC;
    for (int i = 0; i < MS2_LOG_FIELD_COUNT; i++) {
        const Ms2LogField& f = MS2_LOG_FIELDS[i];
        putField(p, f.type, f.name, f.units, f.scale, f.transform, f.digits, f.category);
        p += FIELD_DESC;
    }
    putField(p, MLG_U16, "GPS Speed", "km/h", 0.1f, 0.0f, 1, "GPS"); p += FIELD_DESC;
    putField(p, MLG_S32, "GPS Lat", "deg", 1e-7f, 0.0f, 6, "GPS"); p += FIELD_DESC;
    putField(p, MLG_S32, "GPS Lon", "deg", 1e-7f, 0.0f, 6, "GPS"); p += FIELD_DESC;
    putField(p, MLG_U08, "GPS Sats", "", 1.0f, 0.0f, 0, "GPS"); p += FIELD_DESC;
    putField(p, MLG_U16, "Fuel rate", "L/h", 0.01f, 0.0f, 2, "Dash"); p += FIELD_DESC;
    putField(p, MLG_U08, "Dash flags", "", 1.0f, 0.0f, 0, "Dash"); p += FIELD_DESC;
    memcpy(h + infoStart, info, infoLen);

    bool ok = writeRaw(h, total);
    free(h);
    return ok;
}

void addMarker(uint32_t seq, const char* text) {
    if (markerCount >= MAX_MARKERS) {
        memmove(&markers[0], &markers[1], sizeof(Marker) * (MAX_MARKERS - 1));
        markerCount = MAX_MARKERS - 1;
    }
    markers[markerCount].seq = seq;
    strncpy(markers[markerCount].text, text, 49);
    markers[markerCount].text[49] = '\0';
    markerCount++;
}

void emitMarker(const char* text, uint32_t ms) {
    if (!fileT0Set) {
        fileT0 = ms;
        fileT0Set = true;
    }
    if (wfill + MARKER_BYTES > WBUF_SIZE && !flushBuf()) return;
    uint8_t* b = wbuf + wfill;
    memset(b, 0, MARKER_BYTES);
    b[0] = 1;
    b[1] = blockCounter++;
    putBe16(b + 2, (uint16_t)((ms - fileT0) * 100UL));
    strncpy((char*)b + 4, text, 49);
    wfill += MARKER_BYTES;
}

void emitRecord(const Slot& s) {
    if (!fileT0Set) {
        fileT0 = s.ms;
        fileT0Set = true;
    }
    uint8_t* b = wbuf + wfill;
    b[0] = 0;
    b[1] = blockCounter++;
    putBe16(b + 2, (uint16_t)((s.ms - fileT0) * 100UL));
    uint8_t* r = b + 4;
    putBeF(r, (float)(s.ms - fileT0) / 1000.0f);
    memcpy(r + 4, s.data, DATA_BYTES);
    uint8_t crc = 0;
    for (int i = 0; i < REC_BYTES; i++) crc += r[i];
    r[REC_BYTES] = crc;
    wfill += BLOCK_BYTES;
}

uint32_t oldestSeq(uint32_t head) {
    return head > (ringCap - RING_MARGIN) ? head - (ringCap - RING_MARGIN) : 0;
}

void publishFile() {
    uint32_t bytes = fileBytes + wfill;
    uint32_t secs = fileOpen ? (millis() - fileStartMs) / 1000UL : 0;
    bool fo = fileOpen, ev = eventCapture && !recording, rec = recording;
    uint32_t lost = lostRecords;
    portENTER_CRITICAL(&stMux);
    st.fileOpen = fo;
    st.eventFile = ev;
    st.recording = rec;
    st.fileBytes = bytes;
    st.fileSeconds = secs;
    st.lostRecords = lost;
    if (!fo) st.fileName[0] = '\0';
    portEXIT_CRITICAL(&stMux);
}

void closeFile() {
    if (!fileOpen) return;
    flushBuf();
    file.close();
    fileOpen = false;
    eventCapture = false;
    markerCount = 0;
    Serial.printf("[LOG] Файл закрыт: %s, %lu байт\n", st.fileName, (unsigned long)fileBytes);
    publishFile();
    refreshFree();
}

bool openFile(bool isEvent, uint32_t startSeq) {
    if (!mounted || !fsp) return false;
    refreshFree();
    if (st.freeMB < LOG_MIN_FREE_MB) {
        Serial.println("[LOG] Мало места на карте: запись не начата.");
        return false;
    }
    char name[40];
    const TimeData& td = Time.getTime();
    if (Time.isTimeSynced()) {
        snprintf(name, sizeof(name), "%s%04d-%02d-%02d_%02d-%02d-%02d.mlg", isEvent ? "EVT_" : "",
                 td.year, td.month, td.day, td.hour, td.minute, td.second);
    } else {
        // Часы не установлены по GPS - номер по порядку
        Preferences prefs;
        uint32_t n = 1;
        if (prefs.begin("e36_log", false)) {
            n = prefs.getUInt("num", 0) + 1;
            prefs.putUInt("num", n);
            prefs.end();
        }
        snprintf(name, sizeof(name), "%s%05lu.mlg", isEvent ? "EVT_" : "LOG_", (unsigned long)n);
    }
    char path[64];
    snprintf(path, sizeof(path), "%s/%s", LOG_DIR, name);
    if (fsp->exists(path)) {
        size_t l = strlen(name);
        if (l > 4) name[l - 4] = '\0';
        strncat(name, "_2.mlg", sizeof(name) - strlen(name) - 1);
        snprintf(path, sizeof(path), "%s/%s", LOG_DIR, name);
    }
    file = fsp->open(path, FILE_WRITE);
    if (!file) {
        Serial.printf("[LOG] Не удалось создать %s\n", path);
        writeError = true;
        return false;
    }
    fileOpen = true;
    fileBytes = 0;
    wfill = 0;
    blockCounter = 0;
    markerCount = 0;
    fileStartMs = millis();
    writeSeq = startSeq;
    fileT0Set = false;
    lastFlushMs = millis();
    portENTER_CRITICAL(&stMux);
    strncpy(st.fileName, name, sizeof(st.fileName) - 1);
    st.fileName[sizeof(st.fileName) - 1] = '\0';
    portEXIT_CRITICAL(&stMux);
    if (!writeHeader()) {
        file.close();
        fileOpen = false;
        return false;
    }
    Serial.printf("[LOG] Запись в %s\n", path);
    publishFile();
    return true;
}

// Дописать готовые записи из кольца (не больше буфера за проход)
void writePending() {
    uint32_t head = __atomic_load_n(&headSeq, __ATOMIC_ACQUIRE);
    uint32_t oldest = oldestSeq(head);
    if (writeSeq < oldest) {
        lostRecords += oldest - writeSeq;
        writeSeq = oldest;
        addMarker(writeSeq, "DATA LOST (SD SLOW)");
    }
    while (writeSeq < head) {
        // Метки, относящиеся к этой записи
        for (int i = 0; i < markerCount;) {
            if (markers[i].seq <= writeSeq) {
                emitMarker(markers[i].text, ring[writeSeq % ringCap].ms);
                memmove(&markers[i], &markers[i + 1], sizeof(Marker) * (markerCount - i - 1));
                markerCount--;
            } else {
                i++;
            }
        }
        if (wfill + BLOCK_BYTES > WBUF_SIZE) {
            if (!flushBuf()) return;
            break;  // следующую порцию - на следующем проходе
        }
        emitRecord(ring[writeSeq % ringCap]);
        writeSeq++;
    }
    if (millis() - lastFlushMs >= LOG_FLUSH_MS) {
        flushBuf();
        file.flush();
        lastFlushMs = millis();
    }
}

void handleCmd(const CmdMsg& m) {
    uint32_t head = __atomic_load_n(&headSeq, __ATOMIC_ACQUIRE);
    uint32_t oldest = oldestSeq(head);
    switch (m.cmd) {
        case CMD_REC_START:
        case CMD_REC_AUTO: {
            const char* mark = (m.cmd == CMD_REC_AUTO) ? "AUTO START (CAN ON)" : "REC START";
            if (recording) break;
            if (fileOpen) {             // идет файл события - продолжаем его как запись
                recording = true;
                addMarker(m.seq, mark);
                break;
            }
            uint32_t start = m.seq;
            if (m.cmd == CMD_REC_START) {
                uint32_t pre = (uint32_t)LOG_PREROLL_S * LOG_RATE_HZ;
                start = m.seq > pre ? m.seq - pre : 0;
            }
            if (start < oldest) start = oldest;
            if (start > head) start = head;
            if (openFile(false, start)) {
                recording = true;
                addMarker(start, mark);
            } else {
                recWanted = false;
                autoRec = false;
            }
            break;
        }
        case CMD_REC_STOP:
            if (resumeKind == 1) resumeKind = 0;   // остановили, пока карта переподключалась
            if (!recording && !fileOpen) break;
            recording = false;
            if (fileOpen) {
                addMarker(head, "REC STOP");
                while (fileOpen && !writeError && writeSeq < __atomic_load_n(&headSeq, __ATOMIC_ACQUIRE)) {
                    writePending();
                }
                closeFile();
            }
            break;
        case CMD_EVENT: {
            if (fileOpen) {
                addMarker(m.seq, m.text);
                if (eventCapture) eventEndMs = millis() + (uint32_t)LOG_EVENT_POST_S * 1000UL;
                break;
            }
            uint32_t pre = (uint32_t)LOG_EVENT_PRE_S * LOG_RATE_HZ;
            uint32_t start = m.seq > pre ? m.seq - pre : 0;
            if (start < oldest) start = oldest;
            if (openFile(true, start)) {
                eventCapture = true;
                eventEndMs = millis() + (uint32_t)LOG_EVENT_POST_S * 1000UL;
                addMarker(m.seq, m.text);
                portENTER_CRITICAL(&stMux);
                st.eventFiles++;
                portEXIT_CRITICAL(&stMux);
            }
            break;
        }
        case CMD_MARK:
            if (fileOpen) addMarker(m.seq, m.text);
            break;
        case CMD_SHUTDOWN:
            recording = false;
            resumeKind = 0;
            if (fileOpen) {
                while (fileOpen && !writeError && writeSeq < __atomic_load_n(&headSeq, __ATOMIC_ACQUIRE)) {
                    writePending();
                }
                closeFile();
            }
            unmountCard();
            if (shutdownDone) xSemaphoreGive(shutdownDone);
            break;
    }
    publishFile();
}

void writerTask(void*) {
    bool stopped = false;
    for (;;) {
        CmdMsg m;
        while (xQueueReceive(cmdQ, &m, 0) == pdTRUE) {
            handleCmd(m);
            if (m.cmd == CMD_SHUTDOWN) stopped = true;
        }
        if (stopped) {             // после сна плата перезагружается - задача больше не нужна
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        uint32_t now = millis();
        if (!mounted && fsUsers == 0 && (forceMount || now - lastMountTryMs > 15000UL)) {
            mountCard();
        } else if (mounted && forceMount) {
            forceMount = false;
            refreshFree();
            Serial.printf("[LOG] Карта на месте: %lu МБ, свободно %lu МБ, файл: %s\n",
                          (unsigned long)st.totalMB, (unsigned long)st.freeMB,
                          st.fileOpen ? st.fileName : "нет");
        }

        // Карта снова на месте после ошибки - продолжаем с первой незаписанной записи
        if (resumeKind && mounted && !fileOpen) {
            uint32_t head = __atomic_load_n(&headSeq, __ATOMIC_ACQUIRE);
            uint32_t start = writeSeq;
            if (start < oldestSeq(head)) start = oldestSeq(head);
            bool asEvent = (resumeKind == 2);
            writeError = false;
            if (openFile(asEvent, start)) {
                if (asEvent) eventCapture = true;
                else recording = true;
                addMarker(start, "RESUMED AFTER SD ERROR");
                Serial.println("[LOG] Запись продолжена в новом файле после ошибки карты.");
            } else if (!asEvent) {
                recWanted = false;
            }
            resumeKind = 0;
        }

        if (fileOpen) {
            writePending();
            if (writeError) {
                Serial.println("[LOG] Ошибка записи на карту: файл закрыт, переподключаю карту.");
                resumeKind = recording ? 1 : (eventCapture ? 2 : 0);
                file.close();
                fileOpen = false;
                eventCapture = false;
                recording = false;          // recWanted не трогаем: запись продолжится после переподключения
                setStatus([](LoggerStatus& s) { s.sd = SdState::ERROR; s.sdErrors++; });
                if (fsUsers == 0) {
                    unmountCard();
                    lastMountTryMs = millis() - 13000UL;  // переподключение через ~2 с
                }
            } else if (eventCapture && !recording && (int32_t)(now - eventEndMs) >= 0 &&
                       writeSeq >= __atomic_load_n(&headSeq, __ATOMIC_ACQUIRE)) {
                closeFile();
            } else if (now - lastFreeMs > 30000UL) {
                refreshFree();
                if (st.freeMB < LOG_MIN_FREE_MB / 4) {
                    Serial.println("[LOG] Карта заполнена: запись остановлена.");
                    recording = false;
                    recWanted = false;
                    closeFile();
                }
            }
        } else if (mounted && now - lastFreeMs > 60000UL) {
            refreshFree();
        }

        busyFlag = eventCapture || (fileOpen && writeSeq < __atomic_load_n(&headSeq, __ATOMIC_ACQUIRE));
        publishFile();
        vTaskDelay(pdMS_TO_TICKS(25));
    }
}

void pushRecord(uint32_t now) {
    if (!ring) return;
    uint32_t seq = headSeq;
    Slot& s = ring[seq % ringCap];
    s.ms = now;
    uint8_t* p = s.data;
    for (int i = 0; i < MS2_LOG_FIELD_COUNT; i++) {
        const Ms2LogField& f = MS2_LOG_FIELDS[i];
        memcpy(p, &grp[f.group][f.offset], f.size);
        p += f.size;
    }
    const GpsData& g = Gps.getData();
    bool fix = g.hasFix;
    float spd = g.speed_kmh;
    putBe16(p, (uint16_t)lroundf((spd > 0.0f ? spd : 0.0f) * 10.0f)); p += 2;
    putBe32(p, fix ? (uint32_t)(int32_t)llround(g.latitude * 1e7) : 0); p += 4;
    putBe32(p, fix ? (uint32_t)(int32_t)llround(g.longitude * 1e7) : 0); p += 4;
    *p++ = g.satellites;
    float rate = Trip.getData().fuel_rate_lh;
    putBe16(p, (uint16_t)lroundf((rate > 0.0f ? rate : 0.0f) * 100.0f)); p += 2;
    *p++ = (CanBus.isDemo() ? 0x01 : 0) | (fix ? 0x02 : 0);
    __atomic_store_n(&headSeq, seq + 1, __ATOMIC_RELEASE);
}

void raiseEvent(bool restart, const char* text) {
    portENTER_CRITICAL(&stMux);
    if (restart) st.ecuRestarts++;
    else st.syncLosses++;
    portEXIT_CRITICAL(&stMux);
    Serial.printf("[LOG] Событие: %s\n", text);
    sendCmd(CMD_EVENT, headSeq, text);
}

}  // namespace

// =============================================================================
void CanLogger::init() {
    memset(&st, 0, sizeof(st));
    memset(grp, 0, sizeof(grp));
    st.sd = SD_ENABLED ? SdState::NO_CARD : SdState::OFF;

    // Черный ящик в PSRAM: на 25% больше записей, чем нужно при 20 Гц (запас по частоте)
    uint32_t want = (uint32_t)LOG_RING_S * LOG_RATE_HZ * 5 / 4;
    while (want >= 200 && !ring) {
        ring = (Slot*)heap_caps_malloc((size_t)want * sizeof(Slot), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!ring) want /= 2;
    }
    ringCap = ring ? want : 0;
    st.ringSeconds = ring ? (uint16_t)(ringCap / LOG_RATE_HZ * 4 / 5) : 0;

    wbuf = (uint8_t*)heap_caps_malloc(WBUF_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    cmdQ = xQueueCreate(16, sizeof(CmdMsg));
    shutdownDone = xSemaphoreCreateBinary();
    Serial.printf("[LOG] Запись %d байт, %d каналов; черный ящик %u с (%lu кБ PSRAM)\n",
                  REC_BYTES, FIELD_COUNT, (unsigned)st.ringSeconds,
                  (unsigned long)(ringCap * sizeof(Slot) / 1024));
    if (!ring || !wbuf || !cmdQ) {
        Serial.println("[LOG] Нет памяти для записи логов.");
        return;
    }
#if SD_ENABLED
    lastMountTryMs = millis() - 20000UL;  // первая попытка сразу
    writerStarted = xTaskCreatePinnedToCore(writerTask, "log_sd", 6144, nullptr, 2, nullptr, 0) == pdPASS;
#endif
}

void CanLogger::onFrame(uint32_t canId, const uint8_t* d, uint8_t len) {
    if (len < 8 || canId < MS2_BASE_ID_ADV) return;
    uint32_t g = canId - MS2_BASE_ID_ADV;
    if (g > MS2_MAX_GROUP) return;
    memcpy(grp[g], d, 8);

    if (g == 43) {
        uint8_t cnt = d[0];
        if (!st.group43Seen) {
            portENTER_CRITICAL(&stMux);
            st.group43Seen = true;
            portEXIT_CRITICAL(&stMux);
        }
        if (syncValid && cnt > lastSync) {
            char t[48];
            snprintf(t, sizeof(t), "SYNC LOSS %u reason %u", (unsigned)cnt, (unsigned)d[1]);
            raiseEvent(false, t);
        }
        syncValid = true;
        lastSync = cnt;   // после перезагрузки ЭБУ счетчик начинается с 0 - это не событие
        return;
    }
    if (g != 0) return;

    uint32_t now = millis();
    uint16_t secL = be16(d);
    if (simPending) {
        simPending = false;
        raiseEvent(true, simText);
    } else if (secLValid) {
        uint32_t gap = now - lastG0Ms;
        if (secL + 2 < lastSecL) {
            char t[48];
            if (gap < 5000UL) {
                // ЭБУ запустился заново почти без паузы: сбой или быстрое выкл/вкл зажигания
                // (отличить нельзя - пауза перезагрузки MS2 бывает и 2-3 с)
                snprintf(t, sizeof(t), "ECU RESET/KEY CYCLE SecL %u->%u %.1fs", (unsigned)lastSecL,
                         (unsigned)secL, gap / 1000.0f);
                raiseEvent(true, t);
            } else {
                snprintf(t, sizeof(t), "IGNITION OFF/ON %.0fs", gap / 1000.0f);
                sendCmd(CMD_MARK, headSeq, t);
            }
        } else if (gap > 1000UL) {
            char t[48];
            snprintf(t, sizeof(t), "CAN GAP %.1fs", gap / 1000.0f);
            sendCmd(CMD_MARK, headSeq, t);
        }
    }
    // Зажигание включено: первая группа 0 после тишины (запоминаем, с какой записи начать лог)
    if (!ignOn) {
        ignOn = true;
        ignOnSinceMs = now;
        ignStartSeq = headSeq;
        lastAutoTryMs = 0;
        Serial.println("[LOG] CAN появился - зажигание включено");
    }

    secLValid = true;
    lastSecL = secL;
    lastG0Ms = now;
    pushRecord(now);
}

namespace {
void ignitionOff() {
    ignOn = false;
    autoSuppressed = false;   // следующее включение зажигания снова включит автозапись
    if (autoRec && recWanted) {
        recWanted = false;
        sendCmd(CMD_REC_STOP, headSeq, nullptr);
        Serial.println("[LOG] CAN молчит - зажигание выключено, автозапись остановлена");
    }
    autoRec = false;
}
}  // namespace

void CanLogger::update() {
    uint32_t now = millis();
    // CAN молчит дольше LOG_AUTOSTOP_S - зажигание выключено. Перезагрузка ЭБУ и быстрое
    // выкл/вкл зажигания короче, файл они не закрывают.
    if (ignOn && now - lastG0Ms > (uint32_t)LOG_AUTOSTOP_S * 1000UL) {
        ignitionOff();
    }
#if LOG_AUTOSTART
    // Зажигание включено (CAN идет >= 1 с), записи нет и ее не выключали вручную - включаем.
    // Лог начинается с первой записи после включения зажигания (она еще в черном ящике),
    // поэтому ожидание карты (подключается в первые секунды) ничего не теряет. Повтор раз в 2 с.
    if (ignOn && !recWanted && !autoSuppressed && writerStarted && now - ignOnSinceMs >= 1000UL &&
        (lastAutoTryMs == 0 || now - lastAutoTryMs > 2000UL)) {
        lastAutoTryMs = now;
        if (mounted && st.sd == SdState::READY) {
            recWanted = true;
            autoRec = true;
            sendCmd(CMD_REC_AUTO, ignStartSeq, nullptr);
            Serial.println("[LOG] Зажигание включено - автозапись");
        }
    }
#endif
}

bool CanLogger::toggleRecording() {
    recWanted = !recWanted;
    if (recWanted) {
        autoRec = false;                // включили вручную - автоостановка не трогает
    } else {
        autoRec = false;
        if (ignOn) autoSuppressed = true;   // до следующего включения зажигания
    }
    sendCmd(recWanted ? CMD_REC_START : CMD_REC_STOP, headSeq, nullptr);
    Serial.printf("[LOG] Ручная запись: %s\n", recWanted ? "ВКЛ" : "выкл");
    return recWanted;
}

void CanLogger::shutdown() {
    if (!cmdQ || !shutdownDone || !writerStarted) return;
    sendCmd(CMD_SHUTDOWN, headSeq, nullptr);
    xSemaphoreTake(shutdownDone, pdMS_TO_TICKS(3000));
}

void CanLogger::getStatus(LoggerStatus& out) {
    portENTER_CRITICAL(&stMux);
    out = st;
    portEXIT_CRITICAL(&stMux);
    // Пока команда не обработана, показываем желаемое состояние
    if (recWanted && !out.fileOpen && out.sd == SdState::READY) out.recording = true;
    out.autoRec = autoRec && recWanted;
}

bool CanLogger::isBusy() {
    return busyFlag;
}

fs::FS* CanLogger::beginFsUse() {
    fsUsers++;
    if (!mounted || !fsp) {
        fsUsers--;
        return nullptr;
    }
    return fsp;
}

void CanLogger::endFsUse() {
    if (fsUsers > 0) fsUsers--;
}

bool CanLogger::isActiveFile(const char* name) {
    bool same;
    portENTER_CRITICAL(&stMux);
    same = st.fileOpen && strcmp(st.fileName, name) == 0;
    portEXIT_CRITICAL(&stMux);
    return same;
}

void CanLogger::checkCardNow() {
    forceMount = true;
}

void CanLogger::simulateEvent(const char* text) {
    strncpy(simText, text, sizeof(simText) - 1);
    simText[sizeof(simText) - 1] = '\0';
    simPending = true;
}
