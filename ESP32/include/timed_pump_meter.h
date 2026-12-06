#pragma once
#include <cstdint>

namespace irrigation {
// Estimates volume from commanded relay ON time, NOT measured water flow.
// One owner calls all methods. Unsigned subtraction tolerates millis rollover.
class TimedPumpMeter {
    double rate_;
    bool running_ = false, initialized_ = false;
    uint32_t lastMs_ = 0;
    uint64_t totalOnMs_ = 0, sessionStartMs_ = 0, sessionEndMs_ = 0;
public:
    explicit TimedPumpMeter(double mlPerSec) : rate_(mlPerSec) {}
    void update(uint32_t now) {
        if (initialized_ && running_) totalOnMs_ += uint32_t(now - lastMs_);
        lastMs_ = now;
        initialized_ = true;
    }
    void beginSession(uint32_t now) {
        update(now);
        if (running_) return;
        sessionStartMs_ = sessionEndMs_ = totalOnMs_;
        running_ = true;
    }
    void endSession(uint32_t now) {
        update(now);
        if (!running_) return;
        sessionEndMs_ = totalOnMs_;
        running_ = false;
    }
    double totalMl() const { return double(totalOnMs_) * rate_ / 1000.0; }
    double sessionMl() const { return double((running_ ? totalOnMs_ : sessionEndMs_) - sessionStartMs_) * rate_ / 1000.0; }
    uint64_t totalOnMs() const { return totalOnMs_; }
};
} // namespace irrigation
