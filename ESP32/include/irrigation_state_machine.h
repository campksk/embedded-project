
#pragma once

#include "irrigation_controller.h"
#include <cstdint>

namespace irrigation {

// =====================================
// 1. Configuration
// =====================================

constexpr uint32_t SOAK_MS = 60000; //รอน้ำซึม 60 วินาที
constexpr uint32_t MAX_PUMP_MS = 15000;
constexpr uint32_t NO_FLOW_MS = 3000;

constexpr float MAX_CYCLE_ML = 300.0f;


// =====================================
// 2. System States
// =====================================

enum class State {
    IDLE,
    WATERING,
    SOAKING,
    FAULT
};


// =====================================
// 3. Input จากระบบ Sensor
// =====================================

struct Input {
    uint32_t nowMs;         // เวลาปัจจุบัน
    float soil;             // ความชื้นในดิน (%)
    float tank;             // ระดับน้ำในถัง (%)
    float totalMl;          // ปริมาณน้ำสะสมจาก Flow Sensor
    uint32_t soilSampleMs;  // เวลาที่ได้รับค่าความชื้นล่าสุด
    bool sensorsFresh;      // ข้อมูล Sensor ยังไม่หมดอายุ
};


// =====================================
// 4. Output ของ Controller
// =====================================

struct Output {
    State state;
    bool pumpOn;           // คำสั่งที่ต้องการให้ปั๊มทำ
    float doseMl;          // ปริมาณน้ำเป้าหมายของ Pulse
    const char* reason;    // เหตุผลของการตัดสินใจ
};


// =====================================
// 5. State Machine Controller
// =====================================

class Controller {

private:

    State state_ = State::IDLE;

    uint32_t since_ = 0;
    uint32_t lastFlowMs_ = 0;

    float cycleStartMl_ = 0;
    float pulseStartMl_ = 0;
    float lastTotalMl_ = 0;
    float doseMl_ = 0;

    const char* reason_ = "IDLE";


    // สร้าง Output จากสถานะปัจจุบัน
    Output output() const {

        return {
            state_,
            state_ == State::WATERING,
            doseMl_,
            reason_
        };
    }


    // หยุดระบบเมื่อพบความผิดปกติ
    Output fault(const char* reason) {

        state_ = State::FAULT;
        doseMl_ = 0;
        reason_ = reason;

        return output();
    }


    // เริ่มจ่ายน้ำหนึ่ง Pulse
    Output startPulse(
        const Input& in,
        const Decision& d
    ) {

        // คำนวณปริมาณน้ำที่ยังอนุญาตให้จ่ายได้
        float remaining = MAX_CYCLE_ML -
                          (in.totalMl - cycleStartMl_);

        if (remaining <= 0) {
            return fault("CYCLE_LIMIT");
        }

        // จำกัด Dose ไม่ให้เกินน้ำที่เหลือใน Cycle
        doseMl_ = std::min(d.doseMl, remaining);

        // บันทึกปริมาณน้ำก่อนเริ่มรด
        pulseStartMl_ = in.totalMl;
        lastTotalMl_ = in.totalMl;

        // บันทึกเวลาเริ่มต้น
        since_ = in.nowMs;
        lastFlowMs_ = in.nowMs;

        state_ = State::WATERING;
        reason_ = "WATER_PULSE";

        return output();
    }


public:

    // ฟังก์ชันหลัก เรียกซ้ำตลอดการทำงาน
    Output tick(const Input& in) {

        // ถ้าเกิด Fault แล้ว จะไม่กลับมารดน้ำเอง
        if (state_ == State::FAULT) {
            return output();
        }

        // ตรวจสอบว่าข้อมูล Sensor ยังใหม่อยู่
        if (!in.sensorsFresh) {
            return fault("STALE_SENSOR");
        }

        // เรียก Calculation Engine จาก Phase 1
        auto d = calculate(
            in.soil,
            in.tank,
            state_ != State::IDLE
        );


        // =================================
        // Safety Checking
        // =================================

        if (!std::isfinite(in.totalMl) ||
            in.totalMl < 0 ||
            !std::isfinite(in.soil) ||
            in.soil < 0 || in.soil > 100 ||
            !std::isfinite(in.tank) ||
            in.tank < 0 || in.tank > 100) {

            return fault("INVALID_SENSOR");
        }

        if (in.tank < MIN_TANK) {
            return fault("LOW_WATER");
        }

        // ตรวจสอบ Flow Counter ถูก Reset
        if (state_ != State::IDLE &&
            in.totalMl < lastTotalMl_) {

            return fault("FLOW_COUNTER_RESET");
        }


        // =================================
        // State Machine
        // =================================

        switch (state_) {

        // -----------------------------
        // STATE 1: IDLE
        // -----------------------------

        case State::IDLE:

            doseMl_ = 0;
            reason_ = d.reason;

            if (d.shouldWater) {

                // เริ่ม Cycle ใหม่
                cycleStartMl_ = in.totalMl;

                return startPulse(in, d);
            }

            break;


        // -----------------------------
        // STATE 2: WATERING
        // -----------------------------

        case State::WATERING:

            // ถ้ามีน้ำไหลเพิ่มขึ้น
            // ให้อัปเดตเวลาที่พบการไหลล่าสุด
            if (in.totalMl > lastTotalMl_) {
                lastFlowMs_ = in.nowMs;
            }

            lastTotalMl_ = in.totalMl;

            // ป้องกันปั๊มเปิดนานเกินไป
            if (in.nowMs - since_ >= MAX_PUMP_MS) {
                return fault("PUMP_TIMEOUT");
            }

            // ตรวจสอบปริมาณน้ำที่จ่ายจริง
            if (
                in.totalMl - pulseStartMl_ >= doseMl_ ||
                in.totalMl - cycleStartMl_ >= MAX_CYCLE_ML ||
                in.soil >= TARGET_SOIL
            ) {

                // หยุดปั๊มและเข้าสู่ช่วงรอน้ำซึม
                state_ = State::SOAKING;
                since_ = in.nowMs;
                reason_ = "WAIT_SOAK";

            } else if (
                in.nowMs - lastFlowMs_ >= NO_FLOW_MS
            ) {

                return fault("NO_FLOW");
            }

            break;


        // -----------------------------
        // STATE 3: SOAKING
        // -----------------------------

        case State::SOAKING: {

            lastTotalMl_ = in.totalMl;

            uint32_t elapsed = in.nowMs - since_;

            // รอให้น้ำซึมครบตามเวลาที่กำหนด
            if (elapsed < SOAK_MS) {
                break;
            }

            // ต้องได้รับค่าความชื้นใหม่หลังรอครบ
            if (in.nowMs - in.soilSampleMs >
                elapsed - SOAK_MS) {
                break;
            }

            // Feedback: ตรวจความชื้นหลังรดน้ำ
            if (in.soil >= TARGET_SOIL) {

                // ถึงเป้าหมายแล้ว จบ Cycle
                state_ = State::IDLE;
                doseMl_ = 0;
                reason_ = "TARGET_REACHED";

            } else {

                // ยังไม่ถึงเป้าหมาย คำนวณ Pulse ใหม่
                return startPulse(in, d);
            }

            break;
        }


        // -----------------------------
        // STATE 4: FAULT
        // -----------------------------

        case State::FAULT:

            break;
        }

        return output();
    }


    // Reset Fault หลังผู้ดูแลแก้ไขปัญหาแล้ว
    void resetFault() {

        if (state_ == State::FAULT) {

            state_ = State::IDLE;
            reason_ = "RESET";
        }
    }
};

}
