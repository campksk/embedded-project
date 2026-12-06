#pragma once
#include "irrigation_controller.h"
#include <cstdint>

namespace irrigation {
constexpr uint32_t SOAK_MS = 60000;
constexpr uint32_t MAX_PUMP_MS = 15000;
constexpr uint32_t NO_FLOW_MS = 3000;
constexpr float MAX_CYCLE_ML = 300.0f;

enum class State { IDLE, WATERING, SOAKING, FAULT };

struct Input {
    uint32_t nowMs;
    float soil;
    float tank;
    double totalMl;
    uint32_t soilSampleMs;
    bool sensorsFresh;
};

struct Output {
    State state;
    bool pumpOn;
    float doseMl;
    const char* reason;
};

class Controller {
private:
    State state_ = State::IDLE;
    uint32_t since_ = 0, lastFlowMs_ = 0;
    double cycleStartMl_ = 0, pulseStartMl_ = 0;
    double lastTotalMl_ = 0;
    float doseMl_ = 0;
    const char* reason_ = "IDLE";

    Output output() const {
        return {state_, state_ == State::WATERING, doseMl_, reason_};
    }

    Output fault(const char* reason) {
        state_ = State::FAULT;
        doseMl_ = 0;
        reason_ = reason;
        return output();
    }

    Output startPulse(const Input& in, const Decision& d) {
        double remaining = MAX_CYCLE_ML - (in.totalMl - cycleStartMl_);
        if (remaining <= 0) return fault("CYCLE_LIMIT");
        doseMl_ = static_cast<float>((std::min)(static_cast<double>(d.doseMl), remaining));
        pulseStartMl_ = lastTotalMl_ = in.totalMl;
        since_ = lastFlowMs_ = in.nowMs;
        state_ = State::WATERING;
        reason_ = "WATER_PULSE";
        return output();
    }

public:
    State state() const { return state_; }
    Output tick(const Input& in, float targetSoil = TARGET_SOIL) {
        if (state_ == State::FAULT) return output();
        if (!in.sensorsFresh) return fault("STALE_SENSOR");
        auto d = calculate(in.soil, in.tank, state_ != State::IDLE, targetSoil);
        if (!std::isfinite(in.totalMl) || in.totalMl < 0 ||
            !std::isfinite(in.soil) || in.soil < 0 || in.soil > 100 ||
            !std::isfinite(in.tank) || in.tank < 0 || in.tank > 100 ||
            !std::isfinite(targetSoil) || targetSoil < 0 || targetSoil > 100)
            return fault("INVALID_SENSOR");
        if (in.tank < MIN_TANK) return fault("LOW_WATER");
        if (state_ != State::IDLE && in.totalMl < lastTotalMl_)
            return fault("FLOW_COUNTER_RESET");

        switch (state_) {
        case State::IDLE:
            doseMl_ = 0;
            reason_ = d.reason;
            if (d.shouldWater) {
                cycleStartMl_ = in.totalMl;
                return startPulse(in, d);
            }
            break;

        case State::WATERING:
            if (in.totalMl > lastTotalMl_) lastFlowMs_ = in.nowMs;
            lastTotalMl_ = in.totalMl;
            if (in.nowMs - since_ >= MAX_PUMP_MS)
                return fault("PUMP_TIMEOUT");
            if (in.totalMl - pulseStartMl_ >= doseMl_ ||
                in.totalMl - cycleStartMl_ >= MAX_CYCLE_ML ||
                in.soil >= targetSoil) {
                state_ = State::SOAKING;
                since_ = in.nowMs;
                reason_ = "WAIT_SOAK";
            } else if (in.nowMs - lastFlowMs_ >= NO_FLOW_MS) {
                return fault("NO_FLOW");
            }
            break;

        case State::SOAKING: {
            lastTotalMl_ = in.totalMl;
            uint32_t elapsed = in.nowMs - since_;
            if (elapsed < SOAK_MS) break;
            if (in.nowMs - in.soilSampleMs > elapsed - SOAK_MS) break;
            if (in.soil >= targetSoil) {
                state_ = State::IDLE;
                doseMl_ = 0;
                reason_ = "TARGET_REACHED";
            } else {
                return startPulse(in, d);
            }
            break;
        }
        case State::FAULT:
            break;
        }
        return output();
    }

    void resetFault() {
        if (state_ == State::FAULT) {
            state_ = State::IDLE;
            reason_ = "RESET";
        }
    }
};
}
