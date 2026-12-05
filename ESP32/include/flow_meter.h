
#pragma once

#include <cstdint>

namespace irrigation {

class FlowMeter {

private:

    double pulsesPerLiter_;

    uint32_t previousRaw_ = 0;
    uint64_t totalPulses_ = 0;

    uint64_t sessionStart_ = 0;
    uint64_t sessionEnd_ = 0;
    bool sessionActive_ = false;

    uint64_t rateStartPulses_ = 0;
    uint32_t rateStartMs_ = 0;

    bool rateStarted_ = false;
    float flowLpm_ = 0.0f;


    // แปลงจำนวน Pulse เป็นปริมาณน้ำ (ml)
    double toMl(uint64_t pulses) const {

        return 1000.0 *
               static_cast<double>(pulses) /
               pulsesPerLiter_;
    }


public:

    // รับ Calibration Factor หน่วย Pulse/Liter
    explicit FlowMeter(double pulsesPerLiter)
        : pulsesPerLiter_(pulsesPerLiter) {}


    // อัปเดตจำนวน Pulse และ Flow Rate
    void update(uint32_t rawCount, uint32_t nowMs) {

        // หาจำนวน Pulse ที่เพิ่มขึ้น
        uint32_t delta = rawCount - previousRaw_;

        previousRaw_ = rawCount;

        // สะสม Pulse โดยไม่ Reset
        totalPulses_ += delta;


        // เริ่มต้นการวัด Flow Rate
        if (!rateStarted_) {

            rateStarted_ = true;
            rateStartMs_ = nowMs;
            rateStartPulses_ = totalPulses_;

            return;
        }


        // คำนวณเวลาที่ผ่านไป
        uint32_t elapsed = nowMs - rateStartMs_;


        // คำนวณ Flow Rate ทุก 1 วินาทีขึ้นไป
        if (elapsed >= 1000u) {

            uint64_t ratePulses =
                totalPulses_ - rateStartPulses_;

            flowLpm_ = static_cast<float>(
                static_cast<double>(ratePulses)
                * 60000.0 /
                (pulsesPerLiter_ * elapsed)
            );

            rateStartMs_ = nowMs;
            rateStartPulses_ = totalPulses_;
        }
    }


    // เริ่ม Session ใหม่เมื่อเปิดปั๊ม
    void beginSession() {

        sessionStart_ = totalPulses_;
        sessionEnd_ = totalPulses_;

        sessionActive_ = true;
    }


    // จบ Session เมื่อปิดปั๊ม
    void endSession() {

        if (sessionActive_) {

            sessionEnd_ = totalPulses_;
            sessionActive_ = false;
        }
    }


    // ปริมาณน้ำสะสมทั้งหมด
    double totalMl() const {

        return toMl(totalPulses_);
    }


    // ปริมาณน้ำของ Session ปัจจุบัน/ล่าสุด
    double sessionMl() const {

        return toMl(
            (sessionActive_
                ? totalPulses_
                : sessionEnd_)
            - sessionStart_
        );
    }


    // อัตราการไหลของน้ำ (L/min)
    float flowLpm() const {

        return flowLpm_;
    }


    // จำนวน Pulse สะสม
    uint64_t totalPulses() const {

        return totalPulses_;
    }
};

}
