#include "../include/gateway_control.h"
#include "../include/timed_pump_meter.h"
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
using namespace irrigation;
static bool eq(const char* a,const char* b){return std::strcmp(a,b)==0;}
struct Rig {
    GatewayControl c;
    TimedPumpMeter m;
    bool on = false;
    explicit Rig(float rate): c(DosingMode::TIMED_PUMP,rate),m(rate) {}
    GatewayDecision tick(uint32_t t,float soil=30,float tank=80,bool fresh=true,bool armed=true,bool reset=false,uint32_t age=0) {
        m.update(t);
        auto d=c.tick({t,soil,tank,m.totalMl(),t-age,t,fresh,true},armed,reset);
        if(d.pumpOn && !on)m.beginSession(t);
        if(!d.pumpOn && on)m.endSession(t);
        on=d.pumpOn;
        return d;
    }
};
int main(){
    assert(timedDurationMs(50,10)==5000);
    assert(timedDurationMs(30,10)==3000);
    assert(timedDurationMs(50,5)==5000 && timedPlannedMl(50,5)==25);
    assert(timedDurationMs(50,20)==2500);
    assert(timedDurationMs(0.1f,100)==0);
    assert(timedDurationMs(50,0)==0 && !validPumpRate(NAN));
    Rig uncal(0); auto d=uncal.tick(1000,30,80,true,false);
    assert(!d.pumpOn && eq(d.reason,"TIMED_UNCALIBRATED") && d.previewMl==0);
    assert(eq(uncal.tick(2000).reason,"TIMED_UNCALIBRATED") && !uncal.on);
    Rig dry(10); d=dry.tick(1000,30,80,true,false);
    assert(!d.pumpOn && eq(d.state,"DISARMED") && d.previewMl==50 && dry.m.totalMl()==0);
    assert(!dry.tick(2000,35).pumpOn);
    std::cout<<"Calibration interlock, dry run, duration limits: PASS\n";
    Rig r(10); assert(r.tick(1000).pumpOn);
    assert(r.tick(4000).pumpOn); // No flow timeout intentionally not applied in timed mode.
    assert(r.tick(5999).pumpOn);
    d=r.tick(6000); assert(eq(d.state,"SOAKING")&&!d.pumpOn&&r.m.sessionMl()==50);
    for(uint32_t t=11000;t<66000;t+=5000) assert(eq(r.tick(t,57).state,"SOAKING"));
    assert(eq(r.tick(66000,57,80,true,true,false,1).state,"SOAKING"));
    d=r.tick(66050,57); assert(d.pumpOn&&d.doseMl==30);
    assert(r.tick(69049,57).pumpOn);
    assert(eq(r.tick(69050,57).state,"SOAKING")&&r.m.totalMl()==80&&r.m.sessionMl()==30);
    for(uint32_t t=74050;t<129050;t+=5000) assert(eq(r.tick(t,59).state,"SOAKING"));
    assert(eq(r.tick(129050,60).reason,"TARGET_REACHED")&&!r.on&&r.m.totalMl()==80);
    std::cout<<"Two timed pulses, fresh soak sample, target reached, estimates: PASS\n";
    Rig slow(5); d=slow.tick(1000); assert(d.pumpOn&&d.doseMl==25);
    assert(eq(slow.tick(6000).state,"SOAKING")&&slow.m.totalMl()==25);
    Rig noresponse(10); assert(noresponse.tick(1000).pumpOn);
    assert(eq(noresponse.tick(6000).state,"SOAKING"));
    assert(noresponse.tick(66000,30).pumpOn);
    assert(eq(noresponse.tick(71000).state,"SOAKING"));
    d=noresponse.tick(131000,31); assert(eq(d.reason,"SOIL_NO_RESPONSE")&&!d.pumpOn);
    assert(eq(noresponse.tick(132000,60).state,"FAULT"));
    std::cout<<"Slow pump dose clamp, no soil response, fault latch: PASS\n";
    Rig low(10); assert(low.tick(1000).pumpOn); assert(eq(low.tick(2000,30,5).reason,"LOW_WATER")&&!low.on);
    Rig bad(10); assert(bad.tick(1000).pumpOn); assert(eq(bad.tick(2000,-1).reason,"INVALID_SENSOR")&&!bad.on);
    Rig stale(10); assert(stale.tick(1000).pumpOn); assert(eq(stale.tick(2000,30,80,false).reason,"STALE_SENSOR")&&!stale.on);
    Rig timeout(10); assert(timeout.tick(1000).pumpOn); assert(eq(timeout.tick(16000).reason,"PUMP_TIMEOUT")&&!timeout.on);
    Rig reset(10); assert(reset.tick(1000).pumpOn); assert(!reset.tick(2000,30,80,true,false).pumpOn); assert(reset.m.totalMl()==10);
    assert(eq(reset.tick(3000,30,80,true,false).state,"DISARMED"));
    std::cout<<"Tank, invalid ADC, stale sensors, timeout, disarming: PASS\n";
    Rig limit(2); uint32_t t=1000; float soil=10;
    assert(limit.tick(t,soil).pumpOn);
    for(unsigned i=0;i<6;++i){
        t+=5000; assert(eq(limit.tick(t,soil).state,"SOAKING"));
        t+=60000; soil+=2; d=limit.tick(t,soil);
        if(i<5)assert(d.pumpOn); else assert(eq(d.reason,"TIMED_PULSE_LIMIT")&&!d.pumpOn);
    }
    assert(limit.m.totalMl()==60);
    Rig cap(10); t=1000; soil=10; assert(cap.tick(t,soil).pumpOn);
    for(unsigned i=0;i<6;++i){
        t+=5000; assert(eq(cap.tick(t,soil).state,"SOAKING"));
        t+=60000; soil+=2; d=cap.tick(t,soil);
        if(i<5)assert(d.pumpOn); else assert(eq(d.reason,"CYCLE_LIMIT")&&!d.pumpOn);
    }
    assert(cap.m.totalMl()==300);
    TimedPumpMeter wrap(10); wrap.beginSession(0xffffff00u); wrap.endSession(0x000000f4u);
    assert(wrap.totalOnMs()==500&&wrap.totalMl()==5&&wrap.sessionMl()==5);
    wrap.update(10000); assert(wrap.totalMl()==5);
    std::cout<<"Pulse count, estimated cycle cap, millis rollover: PASS\n";
    std::cout<<"All timed pump tests passed!\n";
}
