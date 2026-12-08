#pragma once
#include <cmath>
#include <algorithm>
namespace irrigation {
constexpr float START_SOIL = 35.0f;
constexpr float TARGET_SOIL = 60.0f;
constexpr float MIN_TANK = 10.0f;
constexpr float KP = 10.0f;
constexpr float MAX_DOSE_ML = 50.0f;
struct Decision { bool shouldWater; float error; float estimatedMl; float doseMl; const char* reason; };
inline Decision calculate(float soil, float tank, bool cycleActive = false, float targetSoil = TARGET_SOIL) {
    if (!std::isfinite(soil) || !std::isfinite(tank) || !std::isfinite(targetSoil) ||
        soil < 0 || soil > 100 || tank < 0 || tank > 100 || targetSoil < 0 || targetSoil > 100)
        return {false,0,0,0,"INVALID_SENSOR"};
    float error = (std::max)(0.0f, targetSoil-soil);
    float estimated = KP*error;
    if (tank < MIN_TANK) return {false,error,estimated,0,"LOW_WATER"};
    if (error == 0) return {false,error,estimated,0,"TARGET_REACHED"};
    if (!cycleActive && soil >= START_SOIL) return {false,error,estimated,0,"IDLE"};
    return {true,error,estimated,(std::min)(estimated,MAX_DOSE_ML),"WATER_PULSE"};
}
}
