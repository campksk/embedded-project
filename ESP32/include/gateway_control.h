#pragma once
#include "irrigation_state_machine.h"

namespace irrigation {
constexpr uint32_t NODE2_CONTROL_STALE_MS = 15000;
constexpr uint32_t TANK_STALE_MS = 2500;
inline int validateSoilPct(int raw, int pct) {
    return (raw <= 0 || raw >= 4095 || pct < 0 || pct > 100) ? -1 : pct;
}
struct GatewaySample {
    uint32_t nowMs;
    float soil;
    float tank;
    double totalMl;
    uint32_t soilSampleMs;
    uint32_t tankSampleMs;
    bool soilReceived;
    bool tankValid;
};
struct GatewayDecision {
    const char* state;
    const char* reason;
    bool pumpOn;
    float doseMl;
    float previewMl;
    float error;
    bool fresh;
};
inline const char* stateName(State s) {
    switch(s) {
    case State::IDLE: return "IDLE";
    case State::WATERING: return "WATERING";
    case State::SOAKING: return "SOAKING";
    case State::FAULT: return "FAULT";
    }
    return "FAULT";
}
class GatewayControl {
    Controller controller_;
    bool started_ = false;
public:
    GatewayDecision tick(const GatewaySample& s, bool enabled, bool reset = false, float targetSoil = TARGET_SOIL) {
        const bool fresh = s.soilReceived && s.tankValid &&
            s.nowMs - s.soilSampleMs <= NODE2_CONTROL_STALE_MS &&
            s.nowMs - s.tankSampleMs <= TANK_STALE_MS;
        const auto preview = calculate(s.soil, s.tank, false, targetSoil);
        const bool valid = std::isfinite(s.soil) && s.soil >= 0 && s.soil <= 100 &&
            std::isfinite(s.tank) && s.tank >= 0 && s.tank <= 100 &&
            std::isfinite(s.totalMl) && s.totalMl >= 0 &&
            std::isfinite(targetSoil) && targetSoil >= 0 && targetSoil <= 100;
        if (!enabled) {
            controller_ = Controller{};
            started_ = false;
            return {"DISARMED", !fresh ? "WAIT_SENSOR" : (!valid ? "INVALID_SENSOR" : preview.reason),
                    false, 0, fresh && valid ? preview.doseMl : 0,
                    fresh && valid ? preview.error : 0, fresh && valid};
        }
        if (!started_) {
            if (!fresh || !valid) return {"WAIT_SENSOR", "WAIT_SENSOR", false, 0, 0, 0, false};
            started_ = true;
        }
        if (reset && fresh && valid && s.tank >= MIN_TANK) controller_.resetFault();
        auto out = controller_.tick({s.nowMs, s.soil, s.tank, s.totalMl, s.soilSampleMs, fresh}, targetSoil);
        return {stateName(out.state), out.reason, out.pumpOn, out.doseMl,
                fresh && valid ? preview.doseMl : 0, fresh && valid ? preview.error : 0, fresh && valid};
    }
};
} // namespace irrigation
