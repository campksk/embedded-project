#include "../include/gateway_control.h"
#include "../include/flow_meter.h"
#include <cassert>
#include <cstring>
#include <iostream>
using namespace irrigation;
static bool eq(const char* a,const char* b){return std::strcmp(a,b)==0;}
int main(){
    assert(validateSoilPct(0,100)==-1);
    assert(validateSoilPct(4095,0)==-1);
    assert(validateSoilPct(-1,30)==-1);
    assert(validateSoilPct(5000,0)==-1);
    assert(validateSoilPct(2000,101)==-1);
    assert(validateSoilPct(2630,30)==30);
    GatewayControl adc;
    assert(adc.tick({1000,30,80,0,1000,1000,true,true},true).pumpOn);
    auto invalid = adc.tick({2000,float(validateSoilPct(4095,0)),80,10,2000,2000,true,true},true);
    assert(!invalid.pumpOn && eq(invalid.state,"FAULT") && eq(invalid.reason,"INVALID_SENSOR"));
    std::cout<<"ADC validation and active pump stop: PASS\n";
    GatewayControl c;
    GatewaySample s={0,30,80,0,0,0,false,false};
    auto o=c.tick(s,true);
    assert(eq(o.state,"WAIT_SENSOR")&&!o.pumpOn);
    s={5000,30,80,0,5000,5000,true,true};
    o=c.tick(s,false);
    assert(eq(o.state,"DISARMED")&&!o.pumpOn&&o.doseMl==0&&o.previewMl==50);
    std::cout<<"Boot wait and disarmed calculation: PASS\n";
    FlowMeter meter(5880);
    meter.update(0,5000);
    o=c.tick(s,true);
    assert(eq(o.state,"WATERING")&&o.pumpOn&&o.doseMl==50);
    meter.beginSession();
    meter.update(147,6000);
    s={6000,30,80,meter.totalMl(),5000,6000,true,true};
    assert(c.tick(s,true).pumpOn);
    meter.update(294,7000);
    s={7000,30,80,meter.totalMl(),5000,7000,true,true};
    o=c.tick(s,true);
    assert(eq(o.state,"SOAKING")&&!o.pumpOn);
    meter.endSession();
    for(uint32_t t=12000;t<=62000;t+=5000){
        s={t,48,80,meter.totalMl(),t,t,true,true};
        assert(eq(c.tick(s,true).state,"SOAKING"));
    }
    s={67000,48,80,meter.totalMl(),65000,67000,true,true};
    assert(eq(c.tick(s,true).state,"SOAKING")); // packet predates end of soak
    s={70000,57,80,meter.totalMl(),70000,70000,true,true};
    o=c.tick(s,true);
    assert(o.pumpOn&&o.doseMl==30);
    meter.beginSession();
    meter.update(471,72000);
    s={72000,57,80,meter.totalMl(),70000,72000,true,true};
    assert(eq(c.tick(s,true).state,"SOAKING"));
    meter.endSession();
    for(uint32_t t=77000;t<132000;t+=5000){
        s={t,59,80,meter.totalMl(),t,t,true,true};
        assert(eq(c.tick(s,true).state,"SOAKING"));
    }
    s={132000,60,80,meter.totalMl(),132000,132000,true,true};
    assert(eq(c.tick(s,true).state,"IDLE"));
    std::cout<<"Two pulses, Node 2 packet timing and target reached: PASS\n";
    GatewayControl stale;
    s={10000,30,80,0,10000,10000,true,true};
    assert(stale.tick(s,true).pumpOn);
    s={11000,30,80,10,11000,11000,true,false};
    o=stale.tick(s,true);
    assert(eq(o.state,"FAULT")&&!o.pumpOn);
    s={12000,30,80,10,12000,12000,true,true};
    assert(eq(stale.tick(s,true).state,"FAULT"));
    s.soil=48;
    assert(eq(stale.tick(s,true,true).state,"IDLE"));
    std::cout<<"Invalid tank, fault latch and local reset: PASS\n";
    GatewayControl lost;
    s={10000,30,80,0,10000,10000,true,true};
    assert(lost.tick(s,true).pumpOn);
    s={26000,30,80,20,10000,26000,true,true};
    o=lost.tick(s,true);
    assert(eq(o.reason,"STALE_SENSOR")&&!o.pumpOn);
    GatewayControl empty;
    s={1000,30,5,0,1000,1000,true,true};
    o=empty.tick(s,true);
    assert(eq(o.reason,"LOW_WATER")&&!o.pumpOn);
    GatewayControl stuck;
    s={1000,30,80,0,1000,1000,true,true};
    assert(stuck.tick(s,true).pumpOn);
    s={4000,30,80,0,4000,4000,true,true};
    o=stuck.tick(s,true);
    assert(eq(o.reason,"NO_FLOW")&&!o.pumpOn);
    std::cout<<"Node 2 stale, low water, and no-flow: PASS\n";
    GatewayControl wrap;
    s={100,48,80,0,0xfffffff0u,0xfffffff0u,true,true};
    o=wrap.tick(s,true);
    assert(o.fresh&&eq(o.state,"IDLE"));
    GatewayControl customTarget;
    s={1000,30,80,0,1000,1000,true,true};
    o=customTarget.tick(s,true,false,70.0f);
    assert(o.pumpOn&&o.error==40.0f&&o.doseMl==50.0f);
    s={2000,65,80,50,2000,2000,true,true};
    o=customTarget.tick(s,true,false,70.0f);
    assert(!o.pumpOn&&eq(o.state,"SOAKING"));
    s={62000,65,80,50,62000,62000,true,true};
    o=customTarget.tick(s,true,false,70.0f);
    assert(o.pumpOn&&o.doseMl==50.0f);
    s={63000,70,80,100,63000,63000,true,true};
    o=customTarget.tick(s,true,false,70.0f);
    assert(!o.pumpOn&&eq(o.state,"SOAKING"));
    s={123000,70,80,100,123000,123000,true,true};
    o=customTarget.tick(s,true,false,70.0f);
    assert(eq(o.state,"IDLE")&&eq(o.reason,"TARGET_REACHED"));
    std::cout<<"Millis rollover freshness and custom target: PASS\nAll revised gateway tests passed!\n";
}
