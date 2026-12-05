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

    double toMl(uint64_t pulses) const {
        return 1000.0 * static_cast<double>(pulses) / pulsesPerLiter_;
    }

public:
    // pulsesPerLiter must be positive and calibrated.
    explicit FlowMeter(double pulsesPerLiter)
        : pulsesPerLiter_(pulsesPerLiter) {}

    // rawCount: free-running 32-bit ISR counter, never reset in software.
    void update(uint32_t rawCount, uint32_t nowMs) {
        // Unsigned subtraction handles a single counter wrap.
        const uint32_t delta = rawCount - previousRaw_;
        previousRaw_ = rawCount;
        totalPulses_ += delta;

        if (!rateStarted_) {
            rateStarted_ = true;
            rateStartMs_ = nowMs;
            rateStartPulses_ = totalPulses_;
            return;
        }

        const uint32_t elapsed = nowMs - rateStartMs_;
        if (elapsed >= 1000u) {
            const uint64_t ratePulses = totalPulses_ - rateStartPulses_;
            flowLpm_ = static_cast<float>(
                static_cast<double>(ratePulses) * 60000.0 /
                (pulsesPerLiter_ * elapsed));
            rateStartMs_ = nowMs;
            rateStartPulses_ = totalPulses_;
        }
    }

    // Call after update(), just before turning on the pump.
    void beginSession() {
        sessionStart_ = totalPulses_;
        sessionEnd_ = totalPulses_;
        sessionActive_ = true;
    }
    // Call after update(), just after switching the pump off.
    void endSession() {
        if (sessionActive_) {
            sessionEnd_ = totalPulses_;
            sessionActive_ = false;
        }
    }
    double totalMl() const { return toMl(totalPulses_); }
    double sessionMl() const {
        return toMl((sessionActive_ ? totalPulses_ : sessionEnd_) - sessionStart_);
    }
    float flowLpm() const { return flowLpm_; }
    uint64_t totalPulses() const { return totalPulses_; }
};

} // namespace irrigation
