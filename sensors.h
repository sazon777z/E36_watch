#ifndef SENSORS_H
#define SENSORS_H

#include <Arduino.h>
#include "config.h"
#include "can_driver.h"

enum class VoltageStatus {
    VOLT_CRITICAL_LOW,   // < 11.5V (Сильный разряд АКБ)
    VOLT_LOW,            // 11.5V - 12.2V (Низкий заряд)
    VOLT_NORMAL_REST,    // 12.2V - 12.8V (Заглушен, норма)
    VOLT_NORMAL_RUNNING, // 13.5V - 14.6V (Запущен, идет заряд генератора)
    VOLT_OVERCHARGE      // > 14.8V (Перезаряд / неисправность реле-регулятора)
};

struct SensorData {
    float batteryVoltage;
    float minCrankVoltage;
    float maxVoltage;
    VoltageStatus voltStatus;
    float tempOutdoor;
    float tempCabin;
    bool ms2Online;
    Ms2Telemetry ms2;
};

// Жест определяется после паузы ~350 мс за последним отпусканием: ровно одно событие
// (клик, двойной или тройной), поэтому двойной клик больше не дает лишний одиночный.
enum class ButtonAction {
    NONE = 0,
    CLICK,
    DOUBLE_CLICK,
    TRIPLE_CLICK,
    HOLD
};

class SensorsManager {
public:
    SensorsManager();

    void init();
    void update();

    const SensorData& getData() const { return data; }
    void resetVoltageExtremes();

    // Проверка кнопки переключения экранов и режимов
    ButtonAction getButtonAction();
    bool isNextButtonPressed();
    bool isNextButtonDoubleClicked();
    bool isNextButtonHeld();

private:
    SensorData data;
    float filteredAdcRaw;

    // Кнопка
    int lastBtnState;
    unsigned long btnPressTime;
    unsigned long lastReleaseTime;
    bool btnPressed;
    bool btnHeldSent;
    uint8_t clickCount;      // коротких нажатий в текущей серии
    ButtonAction currentAction;

    void updateButtonState();
    void updateBatteryVoltage();
    void updateTemperatures();
};

extern SensorsManager Sensors;

#endif // SENSORS_H
