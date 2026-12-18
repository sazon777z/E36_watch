/*
 * ============================================================================
 * ПРОЕКТ: БОРТОВОЙ КОМПЬЮТЕР И ЧАСЫ ДЛЯ BMW E36 (1991)
 * ПЛАТФОРМА: ESP32-S3
 * ДИСПЛЕЙ: GMT024-08 (ST7789 240x320 SPI TFT)
 * 
 * РАСПИНОВКА (PINOUT):
 *   SCL (SCK)  -> GPIO 13
 *   SDA (MOSI) -> GPIO 12
 *   RST        -> GPIO 11
 *   DC         -> GPIO 10
 *   CS         -> GPIO 9
 *   BL         -> GPIO 8 (ШИМ регулировка яркости)
 * 
 * CAN-ШИНА MEGASQUIRT 2 (WCMCU-230 / SN65HVD230):
 *   CTX (CAN TX) -> GPIO 6
 *   CRX (CAN RX) -> GPIO 7
 *   3V3          -> 3.3V (питание)
 *   GND          -> GND (земля)
 * 
 * GPS-МОДУЛЬ U-BLOX NEO-7M:
 *   TX GPS       -> GPIO 44 (RX1 платы ESP32-S3)
 *   RX GPS       -> GPIO 43 (TX1 платы ESP32-S3)
 * 
 * КНОПКИ УПРАВЛЕНИЯ:
 *   КНОПКА      -> GPIO 14 (кнопка переключения экранов к GND)
 *   BOOT        -> GPIO 0 (встроенная кнопка платы)
 *
 * КАРТА SD (логи ЭБУ, модуль MH-SD Card Module, SPI; выводы - в config.h):
 *   MOSI -> GPIO 1, SCK -> GPIO 2, MISO -> GPIO 3, CS -> GPIO 4, 5V, GND
 * ============================================================================
 */

#include <Arduino.h>
#include "config.h"
#include "bmw_theme.h"
#include "display_driver.h"
#include "can_driver.h"
#include "gps_driver.h"
#include "trip_computer.h"
#include "time_keeper.h"
#include "sensors.h"
#include "warning_manager.h"
#include "ui_engine.h"
#include "power_manager.h"
#include "can_logger.h"
#include "wifi_portal.h"

#include <esp_system.h>

// Тайминги выполнения задач
unsigned long lastSensorUpdate = 0;

static const char* getResetReasonStr(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_POWERON:   return "POWER ON";
        case ESP_RST_EXT:       return "RST PIN (EN/RESET)";
        case ESP_RST_SW:        return "SW RESTART";
        case ESP_RST_PANIC:     return "PANIC / CRASH";
        case ESP_RST_INT_WDT:   return "INT WDT";
        case ESP_RST_TASK_WDT:  return "TASK WDT";
        case ESP_RST_WDT:       return "OTHER WDT";
        case ESP_RST_DEEPSLEEP: return "DEEP SLEEP";
        case ESP_RST_BROWNOUT:   return "BROWNOUT (POWER DIP/SHORT)";
        case ESP_RST_SDIO:      return "SDIO";
        case ESP_RST_USB:       return "USB RESET (DTR/UPLOAD)";
        case ESP_RST_JTAG:      return "JTAG RESET";
        case ESP_RST_EFUSE:     return "EFUSE ERROR";
        case ESP_RST_PWR_GLITCH:return "POWER GLITCH";
        case ESP_RST_CPU_LOCKUP:return "CPU LOCKUP";
        default:                return "UNKNOWN";
    }
}

void setup() {
    Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
    // ВАЖНО: В ESP32-S3 Core 3.x (HWCDC.cpp) при tx_timeout_ms = 0 происходит underflow
    // переменной `uint32_t tries = tx_timeout_ms; tries--;` до 4 294 967 295, из-за чего
    // вызов delay(1) зацикливается на 49 дней при закрытом мониторе порта!
    // Установка таймаута в 10 мс позволяет HWCDC корректно зафиксировать timeout,
    // сбросить connected = false и мгновенно сбрасывать данные без блокировки FreeRTOS.
    Serial.setTxTimeoutMs(10);
    Serial.setTxBufferSize(1024);
#endif
    delay(200);

    esp_reset_reason_t rstReason = esp_reset_reason();
    const char* rstStr = getResetReasonStr(rstReason);
    Serial.printf("\n==================================================\n");
    Serial.printf("[BOOT] ПРИЧИНА ЗАГРУЗКИ: %d (%s)\n", (int)rstReason, rstStr);
    Serial.printf("==================================================\n");

    Serial.println("[BMW E36 OBC] Инициализация системы...");

    // 0. Причина пробуждения и освобождение пинов пробуждения (до инициализации CAN)
    Power.init();

    // 1. Инициализация дисплея ST7789 и аппаратного SPI
    if (!Display.init()) {
        Serial.println("[ERROR] Ошибка инициализации дисплея ST7789!");
    } else {
        Serial.println("[OK] Дисплей ST7789 успешно инициализирован.");
    }

    // 2. Инициализация аппаратного контроллера CAN (TWAI) для MegaSquirt 2
    if (!CanBus.init()) {
        Serial.println("[WARN] CAN-шина не запущена, проверьте подключение WCMCU-230.");
    } else {
        Serial.println("[OK] CAN-шина MegaSquirt 2 (500 kbps) запущена.");
    }

    // 3. Инициализация GPS-модуля NEO-7M (UART1 на GPIO 44/43)
    Gps.init();

    // 4. Отображение заставки с причиной загрузки (RST reason).
    // При пробуждении по зажиганию заставку пропускаем, чтобы приборы появились быстрее.
    if (!Power.wokeFromSleep()) {
        char splashMsg[64];
        snprintf(splashMsg, sizeof(splashMsg), "RST: %s", rstStr);
        UI.showBootSplash(splashMsg);
    }

    // 5. Инициализация часов, сенсоров, одометра/расхода, варнингов и UI
    Time.init();
    Trip.init();
    Sensors.init();
    Warnings.init();
    UI.init();

    // 6. Запись логов ЭБУ на microSD (черный ящик в PSRAM) и Wi-Fi для скачивания логов
    Logger.init();
    Portal.init();

    // Разбудили кнопкой при выключенном зажигании - сразу экран LOG (скачать логи по Wi-Fi)
    if (Power.wokeByButton()) {
        UI.setScreen(ScreenId::DATA_LOG);
    }

    lv_obj_invalidate(lv_scr_act());
    lv_timer_handler();

    Serial.println("[OK] Система готова к работе.");
    Serial.printf("[MEM] Free Heap: %u bytes, Free PSRAM: %u bytes\n", 
                  (unsigned int)ESP.getFreeHeap(), (unsigned int)ESP.getFreePsram());
    Serial.printf("[OK] Прошивка v%s\n", FW_VERSION);

    // Сторожевой таймер основного цикла: если loop() зависнет дольше
    // CONFIG_ESP_TASK_WDT_TIMEOUT_S (5 с), плата перезагрузится сама (причина TASK WDT).
    enableLoopWDT();
}

void loop() {
    // 1. Постоянный неблокирующий прием пакетов CAN-шины MegaSquirt 2 (и запись в лог)
    CanBus.update();
    Logger.update();   // автозапись при запуске мотора, автоостановка

    // 2. Постоянное чтение и парсинг потока NMEA от GPS-модуля
    Gps.update();

    // 3. Расчет одометра и расхода топлива
    Trip.update();

    // 4. Wi-Fi страница: таймаут, перезагрузка после обновления прошивки
    Portal.update();

    unsigned long currentMillis = millis();

    // 5. Периодический опрос датчиков, варнингов и АЦП бортсети (каждые 20 мс для четкого считывания кнопки)
    if (currentMillis - lastSensorUpdate >= 20) {
        lastSensorUpdate = currentMillis;
        Sensors.update();
        Warnings.update(Sensors.getData());
    }

    // 6. Обработка команд через Serial (диагностика и стендовое тестирование)
    if (Serial.available()) {
        char c = Serial.read();
        if (c == 'n' || c == 'N') {
            Serial.println("[CMD] 'n' -> Следующий экран");
            UI.nextScreen();
        } else if (c == 'g' || c == 'G') {
            Serial.println("[CMD] 'g' -> Следующий тип датчика");
            UI.nextGaugeType();
        } else if (c == 'd' || c == 'D') {
            CanBus.setDemo(!CanBus.isDemo());
        } else if (c == 'l' || c == 'L') {
            Logger.toggleRecording();
        } else if (c == 'f' || c == 'F') {
            Serial.println("[CMD] 'f' -> Проверка карты SD");
            Logger.checkCardNow();
        } else if (c == 'w' || c == 'W') {
            Portal.toggle();
            if (Portal.isActive()) {
                Serial.printf("[WIFI] Сеть %s, пароль %s, страница http://192.168.4.1\n",
                              Portal.ssid(), Portal.password());
            }
        } else if (c == 'e' || c == 'E') {
            // Проверка черного ящика: в демо - как перезагрузка ЭБУ (SecL с нуля)
            if (CanBus.isDemo()) CanBus.simulateEcuRestart();
            else Logger.simulateEvent("TEST EVENT (serial 'e')");
        } else if (c == 'c' || c == 'C') {
            UI.captureScreen();
        } else if (c == 'h' || c == 'H') {
            Serial.println("[CMD] 'h' -> Имитация удержания кнопки (HOLD)");
            if (UI.getCurrentScreen() == ScreenId::SINGLE_GAUGE) {
                Serial.println("[CMD] Переключение типа датчика");
                UI.nextGaugeType();
            } else if (UI.getCurrentScreen() == ScreenId::OBC_TRIP_FUEL) {
                Trip.resetTrip();
                UI.notifyTripReset();
            } else if (UI.getCurrentScreen() == ScreenId::DATA_LOG) {
                Logger.toggleRecording();
            } else {
                Sensors.resetVoltageExtremes();
            }
        } else if (c == 'r' || c == 'R') {
            Serial.println("[CMD] 'r' -> Сброс одометра поездки");
            Trip.resetTrip();
            UI.notifyTripReset();
        } else if (c == 't' || c == 'T') {
            Serial.println("[TEST] Тест TFT: заливаем базовыми цветами...");
            Display.getTft().fillScreen(0xF800); // Красный
            delay(1000);
            Display.getTft().fillScreen(0x07E0); // Зеленый
            delay(1000);
            Display.getTft().fillScreen(0x001F); // Синий
            delay(1000);
            Display.getTft().fillScreen(0x0000);
            lv_obj_invalidate(lv_scr_act());
            Serial.println("[TEST] Тест завершен, LVGL экран перерисован.");
        } else if (c == 'p' || c == 'P') {
            const GpsData& g = Gps.getData();
            Serial.printf("[GPS] fix=%d sats=%u hdop=%.1f raw=%.1f km/h -> %.1f km/h (moving=%d) | trip=%.3f km\n",
                          g.hasFix ? 1 : 0, g.satellites, g.hdop, g.rawSpeed_kmh, g.speed_kmh,
                          g.moving ? 1 : 0, Trip.getData().trip_distance_km);
        } else if (c == 'z' || c == 'Z') {
            // Часовой пояс: "z5", "z-3" (Bluetooth-приложения больше нет)
            Serial.setTimeout(500);
            long tz = Serial.parseInt();
            if (tz >= -12 && tz <= 14) {
                Time.setTimezoneOffset((int8_t)tz);
                Serial.printf("[CMD] Часовой пояс: UTC%+ld\n", tz);
            } else {
                Serial.println("[CMD] Формат: z<-12..14>, например z5");
            }
        } else if (c == 's' || c == 'S') {
            Serial.println("[CMD] 's' -> Принудительный переход в глубокий сон");
            Power.enterDeepSleep();
        } else if (c == 'q' || c == 'Q') {
            Serial.println("[CMD] Перезагрузка ESP32 (ESP.restart)...");
            delay(100);
            ESP.restart();
        } else if (c >= '1' && c <= '7') {
            ScreenId sid = (ScreenId)(c - '0');
            Serial.printf("[CMD] Прямой переход на экран %d\n", (int)sid);
            UI.setScreen(sid);
        }
    }

    // 7. Обработка нажатий физической кнопки (одиночный, двойной клик, удержание)
    ButtonAction btnAct = Sensors.getButtonAction();
    if (btnAct != ButtonAction::NONE) {
        Power.notifyActivity();
    }
    if (btnAct == ButtonAction::CLICK) {
        Serial.println("[BTN] Одиночный клик -> следующий экран");
        UI.nextScreen();
    } else if (btnAct == ButtonAction::TRIPLE_CLICK) {
        // С любого экрана: запись лога вкл/выкл
        Serial.println("[BTN] Тройной клик -> запись лога вкл/выкл");
        Logger.toggleRecording();
    } else if (btnAct == ButtonAction::DOUBLE_CLICK) {
        if (UI.getCurrentScreen() == ScreenId::SINGLE_GAUGE) {
            Serial.println("[BTN] Двойной клик -> переключение датчика");
            UI.nextGaugeType();
        } else if (UI.getCurrentScreen() == ScreenId::DATA_LOG) {
            Serial.println("[BTN] Двойной клик -> Wi-Fi вкл/выкл");
            Portal.toggle();
        }
    } else if (btnAct == ButtonAction::HOLD) {
        Serial.println("[BTN] Удержание кнопки (>1.0 сек)");
        if (UI.getCurrentScreen() == ScreenId::SINGLE_GAUGE) {
            Serial.println("[BTN] Переключение типа датчика");
            UI.nextGaugeType();
        } else if (UI.getCurrentScreen() == ScreenId::OBC_TRIP_FUEL) {
            Serial.println("[BTN] Сброс суточного одометра");
            Trip.resetTrip();
            UI.notifyTripReset();
        } else if (UI.getCurrentScreen() == ScreenId::DATA_LOG) {
            Serial.println("[BTN] Запись лога вкл/выкл");
            Logger.toggleRecording();
        } else {
            Sensors.resetVoltageExtremes();
        }
    }

    // 5. Обновление системного времени
    Time.update();

    // 6. Интерфейс: данные ~30 Гц, отрисовка LVGL до 60 кадров/с (ограничивает сам LVGL)
    UI.update();

    // 7. Глубокий сон при выключенном зажигании (тишина на CAN-шине)
    Power.update();

    // Небольшая уступка квантов времени для FreeRTOS
    yield();
}
