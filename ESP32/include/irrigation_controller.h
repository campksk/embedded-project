
#pragma once

#include <cmath>
#include <algorithm>

namespace irrigation {

// =====================================
// 1. Control Parameters
// =====================================

constexpr float START_SOIL = 35.0f;
constexpr float TARGET_SOIL = 60.0f;
constexpr float MIN_TANK = 10.0f;

constexpr float KP = 10.0f;
constexpr float MAX_DOSE_ML = 50.0f;


// =====================================
// 2. Structure สำหรับเก็บผลการคำนวณ
// =====================================

struct Decision {
    bool shouldWater;    // ควรรดน้ำหรือไม่
    float error;         // ความชื้นที่ขาด
    float estimatedMl;   // ปริมาณน้ำที่ต้องการโดยประมาณ
    float doseMl;        // ปริมาณน้ำที่จะจ่ายรอบนี้
    const char* reason;  // เหตุผลของการตัดสินใจ
};


// =====================================
// 3. Closed-loop Calculation
// =====================================

inline Decision calculate(
    float soil,
    float tank,
    bool cycleActive = false
) {

    // STEP A: ตรวจสอบความถูกต้องของ Sensor
    if (!std::isfinite(soil) ||
        !std::isfinite(tank) ||
        soil < 0 || soil > 100 ||
        tank < 0 || tank > 100) {

        return {
            false, 0, 0, 0,
            "INVALID_SENSOR"
        };
    }

    // STEP B: คำนวณ Moisture Error
    float error = std::max(
        0.0f, TARGET_SOIL - soil
    );

    // STEP C: คำนวณปริมาณน้ำที่ต้องการ
    float estimated = KP * error;

    // STEP D: ตรวจสอบระดับน้ำในถัง
    if (tank < MIN_TANK) {
        return {
            false, error, estimated, 0,
            "LOW_WATER"
        };
    }

    // STEP E: ความชื้นถึงเป้าหมายแล้ว
    if (error == 0) {
        return {
            false, error, estimated, 0,
            "TARGET_REACHED"
        };
    }

    // STEP F: ยังไม่ถึงเกณฑ์เริ่มรดน้ำ
    if (!cycleActive && soil >= START_SOIL) {
        return {
            false, error, estimated, 0,
            "IDLE"
        };
    }

    // STEP G: จำกัดปริมาณน้ำต่อรอบ
    float dose = std::min(
        estimated, MAX_DOSE_ML
    );

    // STEP H: ส่งผลการคำนวณ
    return {
        true, error, estimated, dose,
        "WATER_PULSE"
    };
}

}
