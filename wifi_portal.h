#ifndef WIFI_PORTAL_H
#define WIFI_PORTAL_H

// =============================================================================
// Точка доступа Wi-Fi и страница в браузере: список логов с карты, скачивание,
// удаление и обновление прошивки (вместо прежнего обновления по Bluetooth).
// Включается двойным кликом на экране LOG, выключается так же или сама через
// WIFI_IDLE_OFF_MS без запросов. Адрес страницы: http://192.168.4.1
// Пароль сети создается случайным при первом включении и хранится в NVS.
// =============================================================================

#include <Arduino.h>
#include "config.h"

class WifiPortal {
public:
    void init();          // пароль из NVS; вызывается в setup()
    void update();        // в loop(): таймаут, перезагрузка после обновления, подтверждение прошивки
    bool toggle();        // true - включена
    void start();
    void stop();
    bool isActive() const;
    const char* ssid() const { return WIFI_AP_SSID; }
    const char* password() const;
    uint8_t clientCount() const;
    bool isUpdating() const;          // идет прием прошивки
    uint32_t updateBytes() const;     // принято байт прошивки
};

extern WifiPortal Portal;

#endif // WIFI_PORTAL_H
