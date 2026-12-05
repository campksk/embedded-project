#include "../include/flow_meter.h"
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>

using irrigation::FlowMeter;

bool near(double a, double b) { return std::abs(a-b) < 0.001; }

int main() {
    FlowMeter f(5880.0);
    f.update(0, 0);
    f.beginSession();
    f.update(294, 1000);
    assert(near(f.totalMl(), 50));
    assert(near(f.sessionMl(), 50));
    assert(near(f.flowLpm(), 3));
    std::cout << "Volume and rate: PASS\n";

    f.beginSession();
    assert(near(f.sessionMl(), 0));
    assert(near(f.totalMl(), 50));
    f.update(588, 2000);
    assert(near(f.totalMl(), 100));
    assert(near(f.sessionMl(), 50));
    std::cout << "Session reset without total reset: PASS\n";

    f.endSession();
    f.update(588, 3000);
    assert(near(f.flowLpm(), 0));
    assert(near(f.totalMl(), 100));
    f.update(784, 5000);
    assert(near(f.flowLpm(), 1));
    assert(near(f.sessionMl(), 50));
    assert(near(f.totalMl(), 1000.0 * 784 / 5880));
    std::cout << "No flow and variable interval: PASS\n";

    FlowMeter wrap(5880.0);
    wrap.update(std::numeric_limits<uint32_t>::max() - 4u,
                std::numeric_limits<uint32_t>::max() - 499u);
    uint64_t before = wrap.totalPulses();
    wrap.beginSession();
    wrap.update(5, 500);
    assert(wrap.totalPulses() - before == 10);
    assert(near(wrap.sessionMl(), 10000.0 / 5880.0));
    assert(near(wrap.flowLpm(), 600000.0 / 5880000.0));
    std::cout << "Pulse counter and millis wrap: PASS\n";
    std::cout << "All tests passed!\n";
}
