#include "../include/irrigation_controller.h"

#include <iostream>
#include <cassert>

using namespace std;


// เทสเด้อ
void test(
    float soil,
    float tank,
    bool active,
    float expected
) {

    auto result = irrigation::calculate(
        soil, tank, active
    );

    cout << soil << " | "
         << tank << " | "
         << active << " | "
         << result.reason << " | "
         << result.doseMl << " ml\n";

    // ตรวจว่าผลตรงกับที่คาดไว้หรือไม่
    assert(result.doseMl == expected);

    assert(
        result.shouldWater == (expected > 0)
    );
}


int main() {

    // 1. ข้อมูล MQTT ปัจจุบัน
    test(48, 78.4, false, 0);

    // 2. ดินแห้ง เริ่มรดน้ำ
    test(30, 78.4, false, 50);

    // 3. ยังอยู่ในรอบการรดน้ำ
    test(48, 78.4, true, 50);

    // 4. ใกล้ความชื้นเป้าหมาย
    test(57, 78.4, true, 30);

    // 5. ความชื้นถึงเป้าหมาย
    test(60, 78.4, true, 0);

    // 6. น้ำในถังไม่เพียงพอ
    test(30, 5, false, 0);

    // 7. Sensor ส่งค่าผิดปกติ
    test(30, -1, false, 0);

    // 8. ค่าอยู่ที่ Start Threshold
    test(35, 78.4, false, 0);

    cout << "All tests passed!\n";

    return 0;
}
