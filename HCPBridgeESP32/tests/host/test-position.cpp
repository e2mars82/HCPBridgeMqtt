#include "../../src/bus_position.h"
#include <cassert>
#include <iostream>
int main(){
 for(int value=0;value<=200;++value){auto s=BusPosition::decode(uint16_t(200<<8)|value);assert(s.currentValid&&s.targetValid);assert(s.current==value);assert(BusPosition::fraction(s.current)>=0&&BusPosition::fraction(s.current)<=1);}
 for(int value=200;value>=0;--value){auto s=BusPosition::decode(uint16_t(value));assert(s.currentValid&&s.targetValid);assert(s.current==value);}
 auto s=BusPosition::decode(0xffff);assert(!s.currentValid&&!s.targetValid);assert(BusPosition::fraction(100)==0.5f);
 std::cout<<"PASS: actual bus position decoder, all 201 opening and closing steps, byte order, invalid sentinel values, 50% conversion\n";
}
