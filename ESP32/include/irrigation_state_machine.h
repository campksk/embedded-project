#pragma once
#include "irrigation_controller.h"
#include <cstdint>

namespace irrigation {
constexpr uint32_t SOAK_MS = 60000;
constexpr uint32_t MAX_PUMP_MS = 15000;
constexpr uint32_t NO_FLOW_MS = 3000;
constexpr float MAX_CYCLE_ML = 300.0f;
// Local, supervised one-shot demo: never a continuous relay override.
constexpr float MANUAL_DOSE_ML = 30.0f;
constexpr uint32_t MANUAL_MAX_MS = 5000;

// Timed mode is explicitly selected, never an automatic fallback on NO_FLOW.
enum class DosingMode { FLOW_SENSOR, TIMED_PUMP };
constexpr uint32_t TIMED_MAX_PULSE_MS = 5000;
constexpr uint32_t TIMED_MIN_PULSE_MS = 50;
constexpr unsigned TIMED_MAX_PULSES = 6;
constexpr unsigned TIMED_PROGRESS_PULSES = 2;
constexpr float TIMED_MIN_PROGRESS_PP = 2.0f;
inline bool validPumpRate(float rate) { return std::isfinite(rate) && rate > 0 && rate <= 1000.0f; }
// Floor duration rather than rounding upward. Reject unrepresentably short doses.
inline uint32_t timedDurationMs(float dose, float rate) {
    if (!validPumpRate(rate) || !std::isfinite(dose) || dose <= 0) return 0;
    const double ms = (std::min)(double(TIMED_MAX_PULSE_MS), double(dose) * 1000.0 / rate);
    return ms >= TIMED_MIN_PULSE_MS ? static_cast<uint32_t>(ms) : 0;
}
inline float timedPlannedMl(float dose, float rate) {
    return static_cast<float>(double(timedDurationMs(dose, rate)) * rate / 1000.0);
}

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
    DosingMode mode_;
    float rate_;
    uint32_t plannedMs_ = 0;
    bool manualUsed_ = false;
    unsigned pulses_ = 0, progressPulses_ = 0;
    float progressSoil_ = 0;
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
        if (mode_ == DosingMode::TIMED_PUMP) {
            if (pulses_ >= TIMED_MAX_PULSES) return fault("TIMED_PULSE_LIMIT");
            plannedMs_ = timedDurationMs(doseMl_, rate_);
            if (plannedMs_ == 0) return fault("TIMED_DOSE_TOO_SHORT");
            doseMl_ = timedPlannedMl(doseMl_, rate_);
            ++pulses_; ++progressPulses_;
        }
        pulseStartMl_ = lastTotalMl_ = in.totalMl;
        since_ = lastFlowMs_ = in.nowMs;
        state_ = State::WATERING;
        reason_ = "WATER_PULSE";
        return output();
    }

public:
    explicit Controller(DosingMode mode = DosingMode::FLOW_SENSOR, float rate = 0)
        : mode_(mode), rate_(rate) {}
    State state() const { return state_; }
    Output tick(const Input& in, float targetSoil = TARGET_SOIL, bool manual = false) {
        if (state_ == State::FAULT) return output();
        if (mode_ == DosingMode::TIMED_PUMP && !validPumpRate(rate_))
            return fault("TIMED_UNCALIBRATED");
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
            if (manual) {
                // One pulse per local manual session. Never resume auto watering.
                if (manualUsed_) { reason_ = "MANUAL_DONE"; break; }
                manualUsed_ = true;
                cycleStartMl_ = in.totalMl;
                const Decision oneShot = {true, 0, MANUAL_DOSE_ML, MANUAL_DOSE_ML, "MANUAL_PULSE"};
                startPulse(in, oneShot);
                if (state_ == State::WATERING) reason_ = "MANUAL_PULSE";
                break;
            }
            reason_ = d.reason;
            if (d.shouldWater) {
                cycleStartMl_ = in.totalMl;
                pulses_ = progressPulses_ = 0;
                progressSoil_ = in.soil;
                return startPulse(in, d);
            }
            break;

        case State::WATERING:
            if (in.totalMl > lastTotalMl_) lastFlowMs_ = in.nowMs;
            lastTotalMl_ = in.totalMl;
            if (manual) {
                if ((mode_ == DosingMode::TIMED_PUMP && in.nowMs - since_ >= plannedMs_) ||
                    in.totalMl - pulseStartMl_ >= doseMl_) {
                    state_ = State::IDLE;
                    doseMl_ = 0;
                    reason_ = "MANUAL_DONE";
                } else if (in.nowMs - since_ >= MANUAL_MAX_MS) {
                    return fault("MANUAL_TIMEOUT");
                } else if (mode_ == DosingMode::FLOW_SENSOR && in.nowMs - lastFlowMs_ >= NO_FLOW_MS) {
                    return fault("NO_FLOW");
                }
                break;
            }
            if (in.nowMs - since_ >= MAX_PUMP_MS)
                return fault("PUMP_TIMEOUT");
            // Timed mode has no actual flow feedback. The estimated counter is
            // based on commanded relay-on duration, and the planned time is
            // independently checked here. MAX_PUMP_MS remains a hard software guard.
            if ((mode_ == DosingMode::TIMED_PUMP && in.nowMs - since_ >= plannedMs_) ||
                in.totalMl - pulseStartMl_ >= doseMl_ ||
                in.totalMl - cycleStartMl_ >= MAX_CYCLE_ML ||
                in.soil >= targetSoil) {
                state_ = State::SOAKING;
                since_ = in.nowMs;
                reason_ = "WAIT_SOAK";
            } else if (mode_ == DosingMode::FLOW_SENSOR && in.nowMs - lastFlowMs_ >= NO_FLOW_MS) {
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
                if (mode_ == DosingMode::TIMED_PUMP && progressPulses_ >= TIMED_PROGRESS_PULSES) {
                    if (in.soil - progressSoil_ < TIMED_MIN_PROGRESS_PP)
                        return fault("SOIL_NO_RESPONSE");
                    progressSoil_ = in.soil;
                    progressPulses_ = 0;
                }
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
