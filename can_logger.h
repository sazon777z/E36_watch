#ifndef CAN_LOGGER_H
#define CAN_LOGGER_H

// =============================================================================
// Запись логов ЭБУ на microSD по данным CAN (Realtime Data Broadcasting MS2).
//
// * Каждая группа 0 (раз в 1/20 с) дает одну запись со всеми каналами из ms2_log_fields.h
//   плюс скорость и координаты GPS дэшборда.
// * Записи всегда идут в кольцевой буфер в PSRAM (последние LOG_RING_S секунд) - «черный ящик».
// * Ручная запись (удержание кнопки на экране LOG) пишет файл YYYY-MM-DD_HH-MM-SS.mlg.
// * Перезагрузка ЭБУ или потеря синхронизации без ручной записи сохраняет файл
//   EVT_*.mlg: LOG_EVENT_PRE_S секунд до события и LOG_EVENT_POST_S после.
//   При ручной записи в файл просто ставится метка (marker) события.
// * На карту пишет отдельная задача на ядре 0: медленная карта не тормозит экран.
// Формат файлов - MLG v2 (MLVLG), открывается в TunerStudio и MegaLogViewer.
// =============================================================================

#include <Arduino.h>
#include <FS.h>
#include "config.h"

enum class SdState : uint8_t {
    OFF = 0,    // карта выключена в config.h
    NO_CARD,    // карта не найдена (нет, не вставлена, ошибка подключения)
    READY,      // готова
    FULL,       // мало места (LOG_MIN_FREE_MB)
    ERROR       // ошибка записи
};

struct LoggerStatus {
    SdState sd;
    uint32_t totalMB;
    uint32_t freeMB;
    bool recording;         // ручная запись включена
    bool fileOpen;          // идет запись в файл (ручная или событие)
    bool eventFile;         // открыт файл события (без ручной записи)
    uint32_t fileBytes;     // размер текущего файла
    uint32_t fileSeconds;   // длительность текущего файла
    char fileName[40];      // имя текущего файла без папки
    uint16_t ecuRestarts;   // перезагрузок ЭБУ с включения дэшборда
    uint16_t syncLosses;    // потерь синхронизации (по Lost Sync Count, группа 43)
    uint16_t eventFiles;    // сохранено файлов событий
    uint32_t lostRecords;   // записей, которые не успели попасть на карту
    uint16_t ringSeconds;   // сколько секунд держит черный ящик (0 - нет памяти)
    bool group43Seen;       // ЭБУ шлет группу 43 (Lost Sync Count)
    bool autoRec;           // запись включена автоматически (мотор завелся)
    uint16_t sdErrors;      // ошибок записи на карту с включения дэшборда
};

class CanLogger {
public:
    void init();
    // Пакет Realtime Data Broadcasting (ID 1520..1583). Вызывается из CanDriver в loop()
    void onFrame(uint32_t canId, const uint8_t* d, uint8_t len);
    // Включить/выключить запись вручную (тройной клик, удержание на экране LOG, 'l').
    // Ручная остановка на работающем моторе отключает автозапись до следующего пуска.
    // Возвращает новое желаемое состояние.
    bool toggleRecording();
    // В loop(): автоостановка, когда CAN молчит, и повтор автозапуска (карту вставили позже)
    void update();
    // Перед сном и перезагрузкой: дописать данные, закрыть файл, отключить карту
    void shutdown();
    void getStatus(LoggerStatus& out);
    // Нельзя засыпать: пишется хвост файла события или есть незаписанные данные
    bool isBusy();

    // Для Wi-Fi страницы. Пока страница работает с файлами, карта не отключается.
    fs::FS* beginFsUse();   // nullptr, если карты нет; иначе после работы вызвать endFsUse()
    void endFsUse();
    bool isActiveFile(const char* name);  // имя без папки

    // Проверка на столе (демо-режим): пометить следующую запись как перезагрузку ЭБУ
    void simulateEvent(const char* text);
    // Команда 'f': сразу проверить карту и напечатать результат в монитор порта
    void checkCardNow();
};

extern CanLogger Logger;

#endif // CAN_LOGGER_H
