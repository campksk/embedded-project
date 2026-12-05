
#include "../include/irrigation_state_machine.h"

#include <cassert>
#include <cstring>
#include <iostream>

using namespace irrigation;


// ตรวจสอบ State, Pump และ Reason
void check(
    Output out,
    State state,
    const char* reason
) {

    assert(out.state == state);

    assert(
        out.pumpOn == (state == State::WATERING)
    );

    assert(
        std::strcmp(out.reason, reason) == 0
    );
}


int main() {

    // ==================================
    // TEST 1: Normal Watering Cycle
    // ==================================

    Controller c;

    auto o = c.tick({
        0, 48, 78.4f, 1000, 0, true
    });

    check(o, State::IDLE, "IDLE");


    // ดินแห้ง เริ่มรดน้ำ
    o = c.tick({
        100, 30, 78.4f, 1000, 100, true
    });

    check(o, State::WATERING, "WATER_PULSE");
    assert(o.doseMl == 50);


    // น้ำไหลไปแล้ว 20 ml
    check(
        c.tick({1100, 30, 78, 1020, 1100, true}),
        State::WATERING,
        "WATER_PULSE"
    );


    // จ่ายน้ำครบ 50 ml
    check(
        c.tick({2600, 32, 78, 1050, 2600, true}),
        State::SOAKING,
        "WAIT_SOAK"
    );


    // ยังรอน้ำซึมไม่ครบ
    check(
        c.tick({30000, 48, 78, 1050, 30000, true}),
        State::SOAKING,
        "WAIT_SOAK"
    );


    // รอครบแล้ว แต่ค่าความชื้นยังเป็นค่าเก่า
    check(
        c.tick({62600, 48, 78, 1050, 62500, true}),
        State::SOAKING,
        "WAIT_SOAK"
    );


    // ได้ข้อมูลใหม่ ความชื้น 57%
    o = c.tick({
        63000, 57, 78, 1050, 63000, true
    });

    check(o, State::WATERING, "WATER_PULSE");
    assert(o.doseMl == 30);


    // จ่ายน้ำเพิ่มครบ 30 ml
    check(
        c.tick({65000, 58, 78, 1080, 65000, true}),
        State::SOAKING,
        "WAIT_SOAK"
    );


    // ความชื้นถึงเป้าหมาย
    check(
        c.tick({125000, 60, 78, 1080, 125000, true}),
        State::IDLE,
        "TARGET_REACHED"
    );

    std::cout << "Normal cycle and fresh sample: PASS\n";


    // ==================================
    // TEST 2: No Water Flow
    // ==================================

    Controller dry;

    dry.tick({0, 30, 80, 0, 0, true});

    check(
        dry.tick({3000, 30, 80, 0, 3000, true}),
        State::FAULT,
        "NO_FLOW"
    );

    // Fault ต้องยังคงอยู่
    check(
        dry.tick({4000, 30, 80, 0, 4000, true}),
        State::FAULT,
        "NO_FLOW"
    );

    dry.resetFault();

    check(
        dry.tick({5000, 48, 80, 0, 5000, true}),
        State::IDLE,
        "IDLE"
    );

    std::cout << "No flow and fault latch: PASS\n";


    // ==================================
    // TEST 3: Low Water
    // ==================================

    Controller low;

    low.tick({0, 30, 80, 0, 0, true});

    check(
        low.tick({1000, 30, 5, 1, 1000, true}),
        State::FAULT,
        "LOW_WATER"
    );


    // ==================================
    // TEST 4: Stale Sensor Data
    // ==================================

    Controller stale;

    stale.tick({0, 30, 80, 0, 0, true});

    check(
        stale.tick({1000, 30, 80, 1, 0, false}),
        State::FAULT,
        "STALE_SENSOR"
    );


    // ==================================
    // TEST 5: Flow Counter Reset
    // ==================================

    Controller reset;

    reset.tick({0, 30, 80, 100, 0, true});

    check(
        reset.tick({1000, 30, 80, 0, 1000, true}),
        State::FAULT,
        "FLOW_COUNTER_RESET"
    );


    // ==================================
    // TEST 6: Pump Timeout
    // ==================================

    Controller timeout;

    timeout.tick({0, 30, 80, 0, 0, true});

    for (uint32_t t = 1000; t < 15000; t += 1000) {

        check(
            timeout.tick({
                t, 30, 80, float(t / 1000), t, true
            }),
            State::WATERING,
            "WATER_PULSE"
        );
    }

    check(
        timeout.tick({15000, 30, 80, 15, 15000, true}),
        State::FAULT,
        "PUMP_TIMEOUT"
    );


    // ==================================
    // TEST 7: Maximum Cycle Volume
    // ==================================

    Controller cap;

    uint32_t t = 0;
    float total = 0;

    // รดน้ำ 6 รอบ รอบละ 50 ml
    for (int i = 0; i < 6; i++) {

        check(
            cap.tick({t, 30, 80, total, t, true}),
            State::WATERING,
            "WATER_PULSE"
        );

        t += 1000;
        total += 50;

        check(
            cap.tick({t, 30, 80, total, t, true}),
            State::SOAKING,
            "WAIT_SOAK"
        );

        t += 60000;
    }

    // จ่ายครบ 300 ml แต่ดินยังแห้ง
    check(
        cap.tick({t, 30, 80, total, t, true}),
        State::FAULT,
        "CYCLE_LIMIT"
    );

    std::cout << "Low water, stale data, counter reset, timeout, cycle limit: PASS\n";

    std::cout << "All tests passed!\n";
}
