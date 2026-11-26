#include "trip_computer.h"
#include "gps_driver.h"
#include "can_driver.h"
#include <Preferences.h>

TripComputer Trip;
static Preferences prefs;

TripComputer::TripComputer()
    : lastUpdateMillis(0),
      lastSaveMillis(0),
      lastSavedOdoKm(0.0),
      lastSavedFuelL(0.0),
      tripTimeAccumSec(0.0f),
      lastDeadTimeUs((float)INJECTOR_DEAD_TIME_US),
      instPrimed(false),
      gpsPaused(false),
      lastGpsMoving(false) {
    memset(&data, 0, sizeof(TripData));
    data.total_odometer_km = 245000.0; // Значение по умолчанию
    data.isLitersPerHour = true;
    resetPeaks();
}

void TripComputer::init() {
    loadFromNvs();
    lastUpdateMillis = millis();
    lastSaveMillis = millis();
    Serial.printf("[TRIP] Инициализация: Общий одометр = %.2f км, Суточный = %.2f км\n",
                  data.total_odometer_km, data.trip_distance_km);
}

void TripComputer::loadFromNvs() {
    prefs.begin("e36_trip", false);
    if (prefs.isKey("total_km_d")) {
        data.total_odometer_km = prefs.getDouble("total_km_d", 245000.0);
    } else {
        data.total_odometer_km = (double)prefs.getFloat("total_km", 245000.0f);
    }

    if (prefs.isKey("trip_km_d")) {
        data.trip_distance_km = prefs.getDouble("trip_km_d", 0.0);
    } else {
        data.trip_distance_km = (double)prefs.getFloat("trip_km", 0.0f);
    }

    if (prefs.isKey("trip_fuel_d")) {
        data.trip_fuel_liters = prefs.getDouble("trip_fuel_d", 0.0);
    } else {
        data.trip_fuel_liters = (double)prefs.getFloat("trip_fuel", 0.0f);
    }

    data.trip_time_sec = prefs.getUInt("trip_time", 0);
    prefs.end();

    lastSavedOdoKm = data.total_odometer_km;
    lastSavedFuelL = data.trip_fuel_liters;
}

void TripComputer::saveToNvs(bool force) {
    // Сохраняем во Flash каждые 0.2 км пробега или раз в минуту, если что-то изменилось
    // (расход на холостых). На стоянке без изменений запись не выполняется.
    // Объем одной записи ~4 значения, NVS распределяет износ по разделу - ресурса хватает на десятки лет.
    bool changed = (data.total_odometer_km != lastSavedOdoKm) || (data.trip_fuel_liters != lastSavedFuelL);
    bool due = (data.total_odometer_km - lastSavedOdoKm >= 0.2) ||
               (changed && (millis() - lastSaveMillis > 60000UL));
    if (force || due) {
        prefs.begin("e36_trip", false);
        prefs.putDouble("total_km_d", data.total_odometer_km);
        prefs.putDouble("trip_km_d", data.trip_distance_km);
        prefs.putDouble("trip_fuel_d", data.trip_fuel_liters);
        prefs.putUInt("trip_time", data.trip_time_sec);
        prefs.end();

        lastSavedOdoKm = data.total_odometer_km;
        lastSavedFuelL = data.trip_fuel_liters;
        lastSaveMillis = millis();
        Serial.printf("[TRIP NVS] Сохранен одометр: %.2f км\n", data.total_odometer_km);
    }
}

void TripComputer::resetPeaks() {
    peaks.peak_boost_bar = 0.0f;
    peaks.max_clt_c = 0.0f;
    peaks.min_afr = 99.0f;
    peaks.max_afr = 0.0f;
    peaks.max_speed_kmh = 0.0f;
    peaks.max_rpm = 0;
    peaks.max_iat_c = 0.0f;
    peaks.peak_instant_fuel = 0.0f;
}

void TripComputer::resetTrip() {
    data.trip_distance_km = 0.0;
    data.trip_fuel_liters = 0.0;
    data.avg_consumption_l_100km = 0.0f;
    data.trip_time_sec = 0;
    data.avg_speed_kmh = 0.0f;
    tripTimeAccumSec = 0.0f;
    resetPeaks();
    saveToNvs(true);
    Serial.println("[TRIP] Суточный одометр и пиковые значения сброшены.");
}

void TripComputer::setTotalOdometer(double km) {
    if (km >= 0.0) {
        data.total_odometer_km = km;
        saveToNvs(true);
        Serial.printf("[TRIP] Установлен общий пробег: %.2f км\n", km);
    }
}

float TripComputer::getFuelRateLitersPerHour() {
    const Ms2Telemetry& ms2 = CanBus.getTelemetry();

    if (!ms2.isOnline || ms2.rpm < 300) {
        return 0.0f;
    }

    // Импульс впрыска: среднее двух банков (при Alternating они одинаковые).
    // Если один банк молчит (0) - берем другой.
    float pwUs;
    if (ms2.pw1_us > 0 && ms2.pw2_us > 0) {
        pwUs = 0.5f * ((float)ms2.pw1_us + (float)ms2.pw2_us);
    } else {
        pwUs = (float)((ms2.pw1_us > ms2.pw2_us) ? ms2.pw1_us : ms2.pw2_us);
    }

    // Мертвое время форсунки - как в ЭБУ: injOpen при 13.2 В плюс battFac на каждый вольт
    // ниже 13.2 В (выше - минус). Напряжение - из CAN (группа 3, сообщение 1523).
    float battV = (ms2.batt_volt >= 8.0f && ms2.batt_volt <= 18.0f) ? ms2.batt_volt : INJECTOR_DEFAULT_BATT_V;
    float deadUs = (float)INJECTOR_DEAD_TIME_US +
                   (float)INJECTOR_BATT_FAC_US_PER_V * (INJECTOR_DEAD_REF_V - battV);
    if (deadUs < 0.0f) deadUs = 0.0f;
    lastDeadTimeUs = deadUs;

    // Полезная часть импульса (форсунка реально открыта), мс
    float effMs = (pwUs - deadUs) / 1000.0f;
    if (effMs <= 0.0f) {
        return 0.0f;
    }

    // Доля времени, когда каждая форсунка открыта. Цикл двигателя = 2 оборота коленвала,
    // т.е. RPM/2 циклов в минуту; за цикл форсунка срабатывает INJ_PULSES_PER_CYCLE раз.
    // Совпадает с DutyCycle1 в TunerStudio (за вычетом мертвого времени).
    float duty = (float)ms2.rpm * 0.5f * (float)INJ_PULSES_PER_CYCLE * effMs / 60000.0f;
    duty = constrain(duty, 0.0f, 1.0f);

    // Все форсунки, сс/мин -> л/ч
    float totalFlowCcMin = duty * INJECTOR_FLOW_CC_MIN * (float)INJECTOR_COUNT;
    return totalFlowCcMin * 0.06f * FUEL_CALIBRATION_FACTOR;
}

void TripComputer::update() {
    unsigned long now = millis();
    if (lastUpdateMillis == 0) {
        lastUpdateMillis = now;
        return;
    }

    float dt = (float)(now - lastUpdateMillis) / 1000.0f;
    lastUpdateMillis = now;

    // Кратковременные подвисания цикла (до 5 с) учитываем полностью, чтобы не терять пробег.
    // Больший интервал - аномалия (например, после сна), такой отрезок пропускаем.
    if (dt <= 0.0f || dt > 5.0f) return;

    // 1. Скорость от GPS и пауза при потере спутников на ходу.
    // Если на ходу спутники пропали (или прием стал плохим), пробег, время и топливо не считаем:
    // иначе литры шли бы без километров и средний расход завышался. На стоянке пропадание
    // спутников паузу не включает - расход на ХХ считается как обычно.
    // Пауза снимается, когда GPS снова уверенно видит, что машина едет или стоит.
    const GpsData& gps = Gps.getData();
    bool gpsTrusted = gps.hasFix && gps.satellites >= GPS_MIN_SATELLITES && gps.hdop <= GPS_MAX_HDOP;
    if (!gpsPaused) {
        if (lastGpsMoving && !gps.moving && !gpsTrusted) {
            gpsPaused = true;
            Serial.println("[TRIP] Спутники пропали на ходу: пробег и расход на паузе");
        }
    } else if (gpsTrusted && (gps.moving || gps.rawSpeed_kmh < GPS_MOVE_START_KMH)) {
        gpsPaused = false;
        Serial.println("[TRIP] GPS снова видит: пробег и расход продолжаются");
    }
    lastGpsMoving = gps.moving;
    data.gps_paused = gpsPaused;

    data.current_speed_kmh = gpsPaused ? 0.0f : gps.speed_kmh;

    // 2. Расчет пройденной дистанции (при скорости > 1.8 км/ч отсекаем шум GPS стоянки)
    if (data.current_speed_kmh > 1.8f) {
        double deltaKm = (double)data.current_speed_kmh * ((double)dt / 3600.0);
        data.trip_distance_km += deltaKm;
        data.total_odometer_km += deltaKm;
        
        // Накопление времени движения в поездке (в секундах)
        tripTimeAccumSec += dt;
        if (tripTimeAccumSec >= 1.0f) {
            uint32_t fullSec = (uint32_t)tripTimeAccumSec;
            data.trip_time_sec += fullSec;
            tripTimeAccumSec -= (float)fullSec;
        }
    }

    // 3. Расчет расхода топлива
    // В демо-режиме (имитация MS2 на столе) топливо в поездку и пики не копим.
    // На паузе GPS (спутники пропали на ходу) топливо тоже не копим.
    const bool demo = CanBus.isDemo();
    float fuelRateLh = getFuelRateLitersPerHour();
    data.fuel_rate_lh = fuelRateLh;

    if (fuelRateLh > 0.05f && !demo && !gpsPaused) {
        // Накапливаем общий расход в поездке с двойной точностью
        double deltaFuel = (double)fuelRateLh * ((double)dt / 3600.0);
        data.trip_fuel_liters += deltaFuel;
    }

    // Мгновенный расход (логика BMW OBC): на месте и ползком - л/ч, в движении - л/100 км.
    // Гистерезис по скорости, чтобы подпись не мигала около порога.
    bool wasLitersPerHour = data.isLitersPerHour;
    if (data.isLitersPerHour) {
        if (data.current_speed_kmh >= FUEL_L100_ON_KMH) data.isLitersPerHour = false;
    } else {
        if (data.current_speed_kmh < FUEL_L100_OFF_KMH) data.isLitersPerHour = true;
    }

    float instRaw = fuelRateLh;
    if (!data.isLitersPerHour) {
        // Здесь скорость >= FUEL_L100_OFF_KMH, деления на ноль нет
        instRaw = constrain(fuelRateLh / data.current_speed_kmh * 100.0f, 0.0f, 99.9f);
    }

    // Сглаживание: CAN дает импульс 20 раз в секунду, GPS скорость - раз в секунду.
    // При смене единиц - сразу новое значение, без плавного "переезда" от л/ч к л/100 км.
    if (!instPrimed || data.isLitersPerHour != wasLitersPerHour) {
        data.instant_consumption = instRaw;
        instPrimed = true;
    } else {
        float k = 1.0f - expf(-dt / FUEL_INST_SMOOTH_S);
        data.instant_consumption += (instRaw - data.instant_consumption) * k;
    }

    // 4. Средний расход за поездку (L / 100 km)
    if (data.trip_distance_km >= 0.05) {
        data.avg_consumption_l_100km = (float)((data.trip_fuel_liters / data.trip_distance_km) * 100.0);
    }

    // 5. Средняя скорость
    if (data.trip_time_sec > 3) {
        data.avg_speed_kmh = (float)((data.trip_distance_km / (double)data.trip_time_sec) * 3600.0);
    }

    // 6. Обновление пиковых параметров за поездку
    if (data.current_speed_kmh > peaks.max_speed_kmh) {
        peaks.max_speed_kmh = data.current_speed_kmh;
    }
    // Пик л/100 км - по сглаженному значению и только на ходу: при трогании с места
    // л/100 км всегда огромные, и пик сразу упирался бы в 99.9
    if (!demo && !data.isLitersPerHour && data.current_speed_kmh >= FUEL_PEAK_MIN_KMH &&
        data.instant_consumption > peaks.peak_instant_fuel) {
        peaks.peak_instant_fuel = data.instant_consumption;
    }

    const Ms2Telemetry& ms2 = CanBus.getTelemetry();
    if (ms2.isOnline && !demo) {
        if (ms2.boost_bar > peaks.peak_boost_bar) {
            peaks.peak_boost_bar = ms2.boost_bar;
        }
        if (ms2.clt_c > peaks.max_clt_c) {
            peaks.max_clt_c = ms2.clt_c;
        }
        if (ms2.rpm > peaks.max_rpm) {
            peaks.max_rpm = ms2.rpm;
        }
        if (ms2.mat_c > peaks.max_iat_c) {
            peaks.max_iat_c = ms2.mat_c;
        }
        if (ms2.rpm > 600 && ms2.afr > 7.0f && ms2.afr < 25.0f) {
            if (ms2.afr < peaks.min_afr) {
                peaks.min_afr = ms2.afr;
            }
            if (ms2.afr > peaks.max_afr) {
                peaks.max_afr = ms2.afr;
            }
        }
    }

    // 7. Периодическое сохранение одометра в энергонезависимую память
    saveToNvs(false);
}
