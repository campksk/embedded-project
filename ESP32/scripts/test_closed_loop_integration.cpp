#include "../include/irrigation_state_machine.h"
#include "../include/flow_meter.h"
#include <cassert>
#include <cmath>
#include <iostream>
using namespace irrigation;
int main() {
    Controller controller;
    FlowMeter meter(5880.0);
    uint32_t raw = 0;
    auto tick = [&](uint32_t now, float soil, float tank, bool fresh) {
        meter.update(raw, now);
        return controller.tick({now, soil, tank, meter.totalMl(), now, fresh});
    };
    assert(tick(0,48,78.4f,true).state == State::IDLE);
    auto out = tick(100,30,78.4f,true);
    assert(out.pumpOn && out.doseMl == 50);
    meter.beginSession();
    raw = 147;
    assert(tick(1100,31,78,true).pumpOn);
    raw = 294;
    out = tick(2100,32,78,true);
    assert(out.state == State::SOAKING && !out.pumpOn);
    meter.endSession();
    assert(std::abs(meter.sessionMl()-50.0)<1e-6);
    assert(tick(32000,57,78,true).state == State::SOAKING);
    out = tick(62100,57,78,true);
    assert(out.pumpOn && out.doseMl == 30);
    meter.beginSession();
    raw += 177; // 30.10 ml; one-pulse resolution limits precision
    out = tick(64100,58,78,true);
    assert(out.state == State::SOAKING && !out.pumpOn);
    meter.endSession();
    out = tick(124100,60,78,true);
    assert(out.state == State::IDLE && !out.pumpOn);
    assert(meter.totalMl()>80 && meter.totalMl()<81);
    std::cout << "FlowMeter + FSM: PASS (two pulses and cumulative feedback)\n";
    out = tick(124200,30,5,true);
    assert(out.state == State::FAULT && !out.pumpOn);
    std::cout << "Low water: PASS\n";
}
