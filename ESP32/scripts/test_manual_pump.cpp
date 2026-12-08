#include "../include/gateway_control.h"
#include <cassert>
#include <cstring>
#include <iostream>
using namespace irrigation;
static GatewaySample sample(uint32_t t, float soil=75, float tank=80, double ml=0, bool fresh=true) {
    return {t,soil,tank,ml,t,t,fresh,fresh};
}
static bool eq(const char* a,const char* b){return std::strcmp(a,b)==0;}
int main(){
    GatewayControl c;
    assert(!c.tick(sample(100),false,false,60,true).pumpOn);
    auto x=c.tick(sample(200),true,false,60,true);
    assert(x.pumpOn && x.doseMl==30 && eq(x.reason,"MANUAL_PULSE"));
    assert(c.tick(sample(1000,75,80,20),true,false,60,true).pumpOn);
    x=c.tick(sample(1200,75,80,30),true,false,60,true);
    assert(!x.pumpOn && eq(x.reason,"MANUAL_DONE"));
    assert(!c.tick(sample(2000,10,80,30),true,true,60,true).pumpOn);
    assert(!c.tick(sample(2100,10,80,30),false,false,60,false).pumpOn);
    assert(c.tick(sample(2200,10,80,30),true,false,60,false).pumpOn);
    GatewayControl n;
    assert(n.tick(sample(100),true,false,60,true).pumpOn);
    x=n.tick(sample(3100),true,false,60,true);
    assert(!x.pumpOn && eq(x.reason,"NO_FLOW"));
    assert(!n.tick(sample(3200),true,true,60,true).pumpOn);
    GatewayControl slow;
    assert(slow.tick(sample(100),true,false,60,true).pumpOn);
    assert(slow.tick(sample(2000,75,80,1),true,false,60,true).pumpOn);
    assert(slow.tick(sample(4000,75,80,2),true,false,60,true).pumpOn);
    x=slow.tick(sample(5100,75,80,3),true,false,60,true);
    assert(!x.pumpOn && eq(x.reason,"MANUAL_TIMEOUT"));
    GatewayControl low;
    x=low.tick(sample(100,75,5),true,false,60,true);
    assert(!x.pumpOn && eq(x.reason,"LOW_WATER"));
    GatewayControl stale;
    assert(stale.tick(sample(100),true,false,60,true).pumpOn);
    x=stale.tick(sample(200,75,80,1,false),true,false,60,true);
    assert(!x.pumpOn && eq(x.reason,"STALE_SENSOR"));
    GatewayControl bad;
    assert(!bad.tick(sample(100,75,80,0,false),true,false,60,true).pumpOn);
    assert(!bad.tick(sample(200),true,true,60,true).pumpOn);
    GatewayControl stop;
    assert(stop.tick(sample(100),true,false,60,true).pumpOn);
    assert(!stop.tick(sample(200),false,false,60,true).pumpOn);
    GatewayControl timed(DosingMode::TIMED_PUMP,35);
    x=timed.tick(sample(100),true,false,60,true);
    assert(x.pumpOn && x.doseMl<=30);
    x=timed.tick(sample(1000),true,false,60,true);
    assert(!x.pumpOn && eq(x.reason,"MANUAL_DONE"));
    GatewayControl uncal(DosingMode::TIMED_PUMP,0);
    assert(!uncal.tick(sample(100),true,false,60,true).pumpOn);
    std::cout<<"manual one-shot, wet soil, no auto repeat, stop, low water, stale, no flow, max time, timed mode: PASS\n";
}
