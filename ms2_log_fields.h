// Создано из таблицы «Megasquirt CAN realtime data broadcast protocol» (msextra, 2016-02-17).
// Только поля с отметкой MS2 = Y из групп, которые умеет MS2/Extra 3.4.4.
// Значение = (raw + transform) * scale, как в формате MLG TunerStudio.
// Масштабы сверены с [OutputChannels] mainController.ini MS2/Extra 3.4.4 и с логом TunerStudio 18.12.2026:
// CAN шлет сырые значения outpc (кроме PW: в CAN уже мкс). Документ msextra дает масштабы MS3 для части полей.
#pragma once
#include <stdint.h>

enum MlgType : uint8_t { MLG_U08 = 0, MLG_S08 = 1, MLG_U16 = 2, MLG_S16 = 3, MLG_U32 = 4, MLG_S32 = 5, MLG_S64 = 6, MLG_F32 = 7 };

struct Ms2LogField {
    uint8_t group;      // группа CAN (ID = база 1520 + группа)
    uint8_t offset;     // смещение в 8 байтах группы
    uint8_t size;       // байт (big-endian)
    uint8_t type;       // MlgType
    const char* name;   // имя канала (как в логах TunerStudio)
    const char* units;
    float scale;
    float transform;
    int8_t digits;
    const char* category;
};

static const uint8_t MS2_LOG_GROUPS[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17, 18, 26, 27, 28, 29, 43, 46, 47, 51, 52, 55, 57, 58, 59 };
static const int MS2_LOG_GROUP_COUNT = sizeof(MS2_LOG_GROUPS);

static const Ms2LogField MS2_LOG_FIELDS[] = {
    {  0, 0, 2, MLG_U16, "SecL",                          "s",     1, 0, 0, "Engine" },
    {  0, 2, 2, MLG_U16, "PW",                            "ms",    0.001, 0, 3, "Fuel" },
    {  0, 4, 2, MLG_U16, "PW2",                           "ms",    0.001, 0, 3, "Fuel" },
    {  0, 6, 2, MLG_U16, "RPM",                           "RPM",   1, 0, 0, "Engine" },
    {  1, 0, 2, MLG_S16, "SPK: Spark Advance",            "deg",   0.1, 0, 1, "Spark" },
    {  1, 2, 1, MLG_U08, "Squirt",                        "",      1, 0, 0, "Status" },
    {  1, 3, 1, MLG_U08, "Engine",                        "",      1, 0, 0, "Status" },
    {  1, 4, 1, MLG_U08, "AFR Target 1",                  "AFR",   0.1, 0, 1, "AFR" },
    {  1, 5, 1, MLG_U08, "AFR Target 2",                  "AFR",   0.1, 0, 1, "AFR" },
    {  2, 0, 2, MLG_S16, "Barometer",                     "kPa",   0.1, 0, 1, "Engine" },
    {  2, 2, 2, MLG_S16, "MAP",                           "kPa",   0.1, 0, 1, "Engine" },
    {  2, 4, 2, MLG_S16, "MAT",                           "C",     0.0555555556, -320, 1, "Engine" },
    {  2, 6, 2, MLG_S16, "CLT",                           "C",     0.0555555556, -320, 1, "Engine" },
    {  3, 0, 2, MLG_S16, "TPS",                           "%",     0.1, 0, 1, "Engine" },
    {  3, 2, 2, MLG_S16, "Batt V",                        "V",     0.1, 0, 1, "Engine" },
    {  3, 4, 2, MLG_S16, "AFR",                           "AFR",   0.1, 0, 1, "AFR" },
    {  3, 6, 2, MLG_S16, "AFR2",                          "AFR",   0.1, 0, 1, "AFR" },
    {  4, 0, 2, MLG_S16, "Knock In",                      "%",     0.1, 0, 1, "Spark" },
    {  4, 2, 2, MLG_S16, "EGO cor1",                      "%",     0.1, 0, 1, "Fuel" },
    {  4, 4, 2, MLG_S16, "EGO cor2",                      "%",     0.1, 0, 1, "Fuel" },
    {  4, 6, 2, MLG_S16, "Fuel: Air cor",                 "%",     0.1, 0, 1, "Fuel" },
    {  5, 0, 2, MLG_S16, "Fuel: Warmup cor",              "%",     1, 0, 0, "Fuel" },
    {  5, 2, 2, MLG_S16, "Accel PW",                      "ms",    0.1, 0, 1, "Fuel" },
    {  5, 4, 2, MLG_S16, "TPS fuel cut",                  "%",     1, 0, 0, "Fuel" },
    {  5, 6, 2, MLG_S16, "Fuel: Baro cor",                "%",     0.1, 0, 1, "Fuel" },
    {  6, 0, 2, MLG_S16, "Fuel: Total cor",               "%",     1, 0, 0, "Fuel" },
    {  6, 2, 2, MLG_S16, "VE1",                           "%",     0.1, 0, 1, "Fuel" },
    {  6, 4, 2, MLG_S16, "VE2",                           "%",     0.1, 0, 1, "Fuel" },
    {  6, 6, 2, MLG_S16, "PWM Idle Duty",                 "%",     0.392, 0, 1, "Idle" },
    {  7, 0, 2, MLG_S16, "SPK: Cold advance",             "deg",   0.1, 0, 1, "Spark" },
    {  7, 2, 2, MLG_S16, "TPSdot",                        "%/s",   0.1, 0, 1, "Engine" },
    {  7, 4, 2, MLG_S16, "MAPdot",                        "kPa/s", 1, 0, 0, "Engine" },
    {  7, 6, 2, MLG_S16, "RPMdot",                        "RPM/s", 10, 0, 0, "Engine" },
    {  8, 0, 2, MLG_S16, "MAFload",                       "%",     0.1, 0, 1, "Fuel" },
    {  8, 2, 2, MLG_S16, "Load",                          "%",     0.1, 0, 1, "Fuel" },
    {  8, 4, 2, MLG_S16, "E85 Fuel Correction",           "%",     1, 0, 0, "Fuel" },
    {  8, 6, 2, MLG_S16, "MAF",                           "g/s",   0.01, 0, 2, "Fuel" },
    {  9, 0, 2, MLG_S16, "O2",                            "V",     0.01, 0, 2, "AFR" },
    {  9, 2, 2, MLG_S16, "O2-2",                          "V",     0.01, 0, 2, "AFR" },
    {  9, 4, 2, MLG_U16, "Dwell",                         "ms",    0.0666, 0, 2, "Spark" },
    {  9, 6, 2, MLG_U16, "Dwell trailing",                "ms",    0.0666, 0, 2, "Spark" },
    { 10, 0, 1, MLG_U08, "status1",                       "",      1, 0, 0, "Status" },
    { 10, 1, 1, MLG_U08, "status2",                       "",      1, 0, 0, "Status" },
    { 10, 2, 1, MLG_U08, "status3",                       "",      1, 0, 0, "Status" },
    { 10, 3, 1, MLG_U08, "status4",                       "",      1, 0, 0, "Status" },
    { 10, 4, 2, MLG_S16, "status5",                       "",      1, 0, 0, "Status" },
    { 11, 0, 2, MLG_S16, "Secondary Load",                "%",     0.1, 0, 1, "Fuel" },
    { 11, 2, 2, MLG_S16, "Ign load",                      "%",     0.1, 0, 1, "Spark" },
    { 11, 4, 2, MLG_S16, "Secondary Ign Load",            "%",     0.1, 0, 1, "Spark" },
    { 11, 6, 2, MLG_S16, "Air temp",                      "C",     0.0555555556, -320, 1, "Engine" },
    { 12, 0, 4, MLG_S32, "WallFuel1",                     "us",    1, 0, 0, "Fuel" },
    { 12, 4, 4, MLG_S32, "WallFuel2",                     "us",    1, 0, 0, "Fuel" },
    { 13, 0, 2, MLG_S16, "gpioadc0",                      "",      1, 0, 0, "Sensors" },
    { 13, 2, 2, MLG_S16, "gpioadc1",                      "",      1, 0, 0, "Sensors" },
    { 13, 4, 2, MLG_S16, "gpioadc2",                      "",      1, 0, 0, "Sensors" },
    { 13, 6, 2, MLG_S16, "gpioadc3",                      "",      1, 0, 0, "Sensors" },
    { 14, 0, 2, MLG_S16, "gpioadc4",                      "",      1, 0, 0, "Sensors" },
    { 14, 2, 2, MLG_S16, "gpioadc5",                      "",      1, 0, 0, "Sensors" },
    { 14, 4, 2, MLG_S16, "gpioadc6",                      "",      1, 0, 0, "Sensors" },
    { 14, 6, 2, MLG_S16, "gpioadc7",                      "",      1, 0, 0, "Sensors" },
    { 15, 0, 2, MLG_S16, "ADC6",                          "",      1, 0, 0, "Sensors" },
    { 15, 2, 2, MLG_S16, "ADC7",                          "",      1, 0, 0, "Sensors" },
    { 17, 0, 2, MLG_S16, "Boost Target",                  "kPa",   0.1, 0, 1, "Boost" },
    { 17, 4, 1, MLG_U08, "Boost Duty",                    "%",     1, 0, 0, "Boost" },
    { 17, 6, 2, MLG_S16, "MAF V",                         "V",     0.001, 0, 3, "Fuel" },
    { 18, 0, 2, MLG_S16, "Seq PW1",                       "ms",    0.001, 0, 3, "Fuel" },
    { 18, 2, 2, MLG_S16, "Seq PW2",                       "ms",    0.001, 0, 3, "Fuel" },
    { 18, 4, 2, MLG_S16, "Seq PW3",                       "ms",    0.001, 0, 3, "Fuel" },
    { 18, 6, 2, MLG_S16, "Seq PW4",                       "ms",    0.001, 0, 3, "Fuel" },
    { 26, 4, 2, MLG_S16, "N2O addfuel",                   "ms",    0.001, 0, 3, "Fuel" },
    { 26, 6, 2, MLG_S16, "SPK: Nitrous Retard",           "deg",   0.1, 0, 1, "Spark" },
    { 27, 0, 2, MLG_S16, "CAN PWM in1",                   "",      1, 0, 0, "CAN" },
    { 27, 2, 2, MLG_S16, "CAN PWM in2",                   "",      1, 0, 0, "CAN" },
    { 27, 4, 2, MLG_S16, "CAN PWM in3",                   "",      1, 0, 0, "CAN" },
    { 27, 6, 2, MLG_S16, "CAN PWM in4",                   "",      1, 0, 0, "CAN" },
    { 28, 0, 2, MLG_U16, "Closed-Loop Idle Target RPM",   "RPM",   1, 0, 0, "Idle" },
    { 28, 2, 2, MLG_S16, "TPS ADC",                       "",      1, 0, 0, "Engine" },
    { 28, 4, 2, MLG_S16, "EAE Load",                      "%",     0.1, 0, 1, "Fuel" },
    { 28, 6, 2, MLG_S16, "AFR Load",                      "%",     0.1, 0, 1, "AFR" },
    { 29, 0, 2, MLG_U16, "EAE1 %",                        "%",     1, 0, 0, "Fuel" },
    { 29, 2, 2, MLG_U16, "EAE2 %",                        "%",     1, 0, 0, "Fuel" },
    { 43, 0, 1, MLG_U08, "Lost Sync Count",               "",      1, 0, 0, "Sync" },
    { 43, 1, 1, MLG_U08, "Lost Sync Reason",              "",      1, 0, 0, "Sync" },
    { 43, 7, 1, MLG_S08, "Timing Err%",                   "%",     0.1, 0, 1, "Sync" },
    { 46, 4, 2, MLG_S16, "InjTiming1",                    "deg",   0.1, 0, 1, "Fuel" },
    { 46, 6, 2, MLG_S16, "InjTiming2",                    "deg",   0.1, 0, 1, "Fuel" },
    { 47, 0, 2, MLG_S16, "Ethanol Percentage",            "%",     0.1, 0, 1, "Fuel" },
    { 51, 0, 1, MLG_U08, "Port A",                        "",      1, 0, 0, "Outputs" },
    { 51, 1, 1, MLG_U08, "Port B",                        "",      1, 0, 0, "Outputs" },
    { 51, 2, 1, MLG_U08, "Port EH",                       "",      1, 0, 0, "Outputs" },
    { 51, 4, 1, MLG_U08, "Port MJ",                       "",      1, 0, 0, "Outputs" },
    { 51, 6, 1, MLG_U08, "Port T",                        "",      1, 0, 0, "Outputs" },
    { 52, 0, 1, MLG_U08, "CAN in1",                       "",      1, 0, 0, "CAN" },
    { 52, 1, 1, MLG_U08, "CAN in2",                       "",      1, 0, 0, "CAN" },
    { 52, 2, 1, MLG_U08, "CAN out",                       "",      1, 0, 0, "CAN" },
    { 52, 3, 1, MLG_U08, "SPK: Knock retard",             "deg",   0.1, 0, 1, "Spark" },
    { 55, 0, 2, MLG_U16, "Loop time",                     "us",    0.6667, 0, 0, "Status" },
    { 57, 0, 2, MLG_S16, "SPK: Base Spark Advance",       "deg",   0.1, 0, 1, "Spark" },
    { 57, 2, 2, MLG_S16, "SPK: Idle Correction Advance",  "deg",   0.1, 0, 1, "Spark" },
    { 57, 4, 2, MLG_S16, "SPK: MAT Retard",               "deg",   0.1, 0, 1, "Spark" },
    { 57, 6, 2, MLG_S16, "SPK: Flex Advance",             "deg",   0.1, 0, 1, "Spark" },
    { 58, 0, 2, MLG_S16, "SPK: Spark Table 1",            "deg",   0.1, 0, 1, "Spark" },
    { 58, 2, 2, MLG_S16, "SPK: Spark Table 2",            "deg",   0.1, 0, 1, "Spark" },
    { 58, 4, 2, MLG_S16, "SPK: Spark Table 3",            "deg",   0.1, 0, 1, "Spark" },
    { 59, 0, 2, MLG_S16, "SPK: Revlim Retard",            "deg",   0.1, 0, 1, "Spark" },
    { 59, 4, 2, MLG_S16, "SPK: External advance",         "deg",   0.1, 0, 1, "Spark" },
    { 59, 6, 2, MLG_S16, "Dead time",                     "ms",    0.001, 0, 3, "Fuel" },
};
static const int MS2_LOG_FIELD_COUNT = sizeof(MS2_LOG_FIELDS) / sizeof(MS2_LOG_FIELDS[0]);
static const int MS2_LOG_FIELD_BYTES = 197;  // сумма size всех полей
