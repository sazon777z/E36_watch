#include "can_driver.h"

CanDriver CanBus;

static inline uint16_t parseUint16BE(const uint8_t* b) {
    return ((uint16_t)b[0] << 8) | (uint16_t)b[1];
}

static inline int16_t parseInt16BE(const uint8_t* b) {
    return (int16_t)(((uint16_t)b[0] << 8) | (uint16_t)b[1]);
}

static inline float convertMs2Temp(int16_t raw) {
#if MS2_TEMP_IS_FAHR
    // Если в MS2 температура транслируется в 0.1 deg F:
    // (Fahrenheit - 32) * 5 / 9
    float degF = (float)raw * 0.1f;
    return (degF - 32.0f) * (5.0f / 9.0f);
#else
    // Если в 0.1 deg C:
    return (float)raw * 0.1f;
#endif
}

CanDriver::CanDriver() : isDriverInstalled(false), demoMode(false) {
    memset(&telemetry, 0, sizeof(Ms2Telemetry));
    telemetry.batt_volt = 12.6f;
    telemetry.clt_c = 20.0f;
    telemetry.mat_c = 20.0f;
    telemetry.afr = 14.7f;
    telemetry.afr_target = 14.7f;
    telemetry.map_kpa = 100.0f;
    telemetry.baro_kpa = 100.0f;
    telemetry.boost_bar = 0.0f;
    telemetry.isOnline = false;
    telemetry.packetsTotal = 0;
    telemetry.busRecoveries = 0;
    telemetry.lastPacketMs = 0;
}

bool CanDriver::init() {
    twai_general_config_t g_config = TWAI_GENERAL_CONFIG_DEFAULT(
        (gpio_num_t)PIN_CAN_TX,
        (gpio_num_t)PIN_CAN_RX,
        TWAI_MODE_NORMAL
    );
    // Допустимо принимать все стандартные сообщения
    twai_timing_config_t t_config = TWAI_TIMING_CONFIG_500KBITS();
    twai_filter_config_t f_config = TWAI_FILTER_CONFIG_ACCEPT_ALL();

    esp_err_t err = twai_driver_install(&g_config, &t_config, &f_config);
    if (err != ESP_OK) {
        Serial.printf("[CAN ERROR] Не удалось установить TWAI драйвер: 0x%x\n", err);
        return false;
    }

    err = twai_start();
    if (err != ESP_OK) {
        Serial.printf("[CAN ERROR] Не удалось запустить TWAI контроллер: 0x%x\n", err);
        return false;
    }

    isDriverInstalled = true;
    Serial.printf("[CAN OK] TWAI инициализирован на скорости %d kbps (TX: GPIO %d, RX: GPIO %d)\n",
                  CAN_SPEED_KBPS, PIN_CAN_TX, PIN_CAN_RX);
    return true;
}

void CanDriver::shutdown() {
    if (!isDriverInstalled) return;
    twai_stop();
    twai_driver_uninstall();
    isDriverInstalled = false;
}

void CanDriver::setDemo(bool on) {
    demoMode = on;
    Serial.printf("[CAN] Демо-режим %s\n", on ? "ВКЛЮЧЕН (имитация MS2)" : "выключен");
}

// Имитация типичного заезда: холостые -> разгон по передачам -> сброс газа (цикл 12 с)
void CanDriver::updateDemo() {
    unsigned long now = millis();
    float t = (float)(now % 12000UL) / 1000.0f;

    float rpm;
    if (t < 2.0f) {
        rpm = 850.0f + 30.0f * sinf(t * 9.0f);                    // холостые
    } else if (t < 9.0f) {
        float g = fmodf(t - 2.0f, 2.33f) / 2.33f;                 // три передачи
        rpm = 3000.0f + g * 4000.0f;
    } else {
        rpm = 7000.0f - (t - 9.0f) / 3.0f * 6100.0f;              // сброс газа
    }
    bool load = (t >= 2.0f && t < 9.0f);

    telemetry.rpm = (uint16_t)rpm;
    telemetry.tps_pct = load ? 95.0f : 0.0f;
    telemetry.map_kpa = load ? 100.0f + (rpm - 3000.0f) / 4000.0f * 120.0f : 35.0f;
    telemetry.baro_kpa = 100.0f;
    telemetry.boost_bar = (telemetry.map_kpa - 100.0f) / 100.0f;
    telemetry.afr = load ? 11.8f + 0.3f * sinf(t * 3.0f) : (rpm > 1200.0f ? 18.5f : 14.7f);
    telemetry.afr_target = load ? 11.8f : 14.7f;
    telemetry.advance_deg = load ? 18.0f - telemetry.boost_bar * 6.0f : 32.0f;
    telemetry.clt_c = 88.0f + 4.0f * sinf((float)now / 20000.0f);
    telemetry.mat_c = 32.0f + (load ? 6.0f : 0.0f);
    telemetry.batt_volt = 14.1f;
    telemetry.pw1_us = load ? (uint16_t)(4000 + rpm) : 2200;
    telemetry.pw2_us = telemetry.pw1_us;
    telemetry.speed_kmh = (uint16_t)(rpm / 60.0f);

    telemetry.isOnline = true;
    telemetry.lastPacketMs = now;
    telemetry.packetsTotal++;
}

void CanDriver::update() {
    if (demoMode) {
        updateDemo();
        return;
    }
    if (!isDriverInstalled) return;

    // Автоматическое восстановление CAN-контроллера при переходе в Bus-Off (помехи / стартер)
    // Состояние шины проверяем не чаще раза в 100 мс; восстановление/перезапуск - не чаще раза в секунду
    static unsigned long lastStatusCheck = 0;
    static unsigned long lastRecoveryAttempt = 0;
    unsigned long now = millis();
    if (now - lastStatusCheck >= 100) {
        lastStatusCheck = now;
        twai_status_info_t status;
        if (twai_get_status_info(&status) == ESP_OK) {
            if (status.state == TWAI_STATE_BUS_OFF) {
                if (now - lastRecoveryAttempt > 1000) {
                    lastRecoveryAttempt = now;
                    if (twai_initiate_recovery() == ESP_OK) {
                        telemetry.busRecoveries++;
                        Serial.printf("[CAN WARN] Обнаружен Bus-Off. Запущено автовосстановление шины (попытка %lu)\n",
                                      (unsigned long)telemetry.busRecoveries);
                    }
                }
            } else if (status.state == TWAI_STATE_STOPPED) {
                if (now - lastRecoveryAttempt > 1000) {
                    lastRecoveryAttempt = now;
                    esp_err_t err = twai_start();
                    if (err == ESP_OK) {
                        Serial.println("[CAN OK] TWAI контроллер успешно перезапущен после восстановления шины.");
                    } else {
                        Serial.printf("[CAN ERROR] Не удалось перезапустить TWAI: 0x%x\n", err);
                    }
                }
            }
        }
    }

    twai_message_t msg;
    // Считываем все накопившиеся в очереди CAN-пакеты (неблокирующий опрос)
    while (twai_receive(&msg, 0) == ESP_OK) {
        parsePacket(msg);
    }

    // Проверка таймаута связи с ЭБУ MegaSquirt 2
    if (telemetry.isOnline && (millis() - telemetry.lastPacketMs > 2500)) {
        telemetry.isOnline = false;
        // Обнуляем динамические параметры, чтобы нигде не использовались устаревшие значения
        telemetry.rpm = 0;
        telemetry.pw1_us = 0;
        telemetry.pw2_us = 0;
        telemetry.tps_pct = 0.0f;
        telemetry.boost_bar = 0.0f;
        telemetry.speed_kmh = 0;
        telemetry.advance_deg = 0.0f;
        telemetry.batt_volt = 0.0f;
        Serial.println("[CAN WARN] Таймаут связи с MegaSquirt 2 (OFFLINE)");
    }
}

void CanDriver::parsePacket(const twai_message_t& msg) {
    if (msg.rtr) return; // Игнорируем RTR запросы

    uint32_t id = msg.identifier;
    const uint8_t* d = msg.data;
    uint8_t len = msg.data_length_code;

    // Проверяем диапазон Realtime Broadcasting (1520..1524)
    if (id >= MS2_BASE_ID_ADV && id <= (MS2_BASE_ID_ADV + 5)) {
        parseMs2RealtimeAdv(id, d, len);
    }
    // Проверяем диапазон Simplified Dash Broadcasting (1512..1514)
    else if (id >= MS2_BASE_ID_DASH && id <= (MS2_BASE_ID_DASH + 3)) {
        parseMs2Dash(id, d, len);
    }
}

void CanDriver::parseMs2RealtimeAdv(uint32_t canId, const uint8_t* d, uint8_t len) {
    if (len < 8) return;

    telemetry.isOnline = true;
    telemetry.lastPacketMs = millis();
    telemetry.packetsTotal++;

    switch (canId) {
        case 1520: // Группа 0: время работы, впрыск, обороты
            // PW по CAN - в мкс (0.001 мс) и для MS2 тоже (документ msextra
            // "CAN realtime data broadcasting format", 2016-02-17). В протоколе TunerStudio
            // у MS2 шаг другой (0.666 мкс) - к CAN это не относится.
            telemetry.pw1_us = parseUint16BE(d + 2);
            telemetry.pw2_us = parseUint16BE(d + 4);
            telemetry.rpm = parseUint16BE(d + 6);
            break;

        case 1521: // Группа 1: УОЗ, флаги, целевой AFR
            telemetry.advance_deg = (float)parseInt16BE(d) * 0.1f;
            telemetry.engine_flags = d[3];
            // afrtgt1 - один байт (байт 4), за ним afrtgt2 (байт 5)
            telemetry.afr_target = (float)d[4] * 0.1f;
            break;

        case 1522: // Группа 2: барометр, MAP, MAT, CLT
            telemetry.baro_kpa = (float)parseInt16BE(d) * 0.1f;
            telemetry.map_kpa = (float)parseInt16BE(d + 2) * 0.1f;
            {
                float amb = (telemetry.baro_kpa >= 50.0f && telemetry.baro_kpa <= 120.0f) ? telemetry.baro_kpa : 100.0f;
                telemetry.boost_bar = (telemetry.map_kpa - amb) / 100.0f;
            }
            telemetry.mat_c = convertMs2Temp(parseInt16BE(d + 4));
            telemetry.clt_c = convertMs2Temp(parseInt16BE(d + 6));
            break;

        case 1523: // Группа 3: Дроссель, Напряжение АКБ, ШЛЗ AFR
            telemetry.tps_pct = (float)parseInt16BE(d) * 0.1f;
            telemetry.batt_volt = (float)parseInt16BE(d + 2) * 0.1f;
            telemetry.afr = (float)parseInt16BE(d + 4) * 0.1f;
            break;

        case 1524: // Группа 4: Детонация, EGT, Скорость
            telemetry.speed_kmh = (uint16_t)((float)parseUint16BE(d + 4) * 0.1f);
            break;
    }
}

void CanDriver::parseMs2Dash(uint32_t canId, const uint8_t* d, uint8_t len) {
    if (len < 8) return;

    telemetry.isOnline = true;
    telemetry.lastPacketMs = millis();
    telemetry.packetsTotal++;

    switch (canId) {
        case 1512: // MAP, RPM, CLT, TPS
            telemetry.map_kpa = (float)parseInt16BE(d) * 0.1f;
            telemetry.boost_bar = (telemetry.map_kpa - 100.0f) / 100.0f;
            telemetry.rpm = parseUint16BE(d + 2);
            telemetry.clt_c = convertMs2Temp(parseInt16BE(d + 4));
            telemetry.tps_pct = (float)parseInt16BE(d + 6) * 0.1f;
            break;

        case 1513: // MAT, УОЗ, AFR, Батарея
            telemetry.mat_c = convertMs2Temp(parseInt16BE(d));
            telemetry.advance_deg = (float)parseInt16BE(d + 2) * 0.1f;
            telemetry.afr = (float)parseInt16BE(d + 4) * 0.1f;
            telemetry.batt_volt = (float)parseInt16BE(d + 6) * 0.1f;
            break;

        case 1514: // VSS Скорость
            telemetry.speed_kmh = (uint16_t)((float)parseUint16BE(d) * 0.1f);
            break;
    }
}
