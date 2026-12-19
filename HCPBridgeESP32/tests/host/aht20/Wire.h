
#pragma once
#include "Arduino.h"
#include <vector>
#include <deque>
#include <cassert>
class TwoWire {
public:
 bool nack=false,busy=false,calibrated=true,corrupt=false,shortRead=false,failByte=false;
 bool fullStatus=true,rejectStatusCommand=true,rejectLegacyInit=false,registerSupport=true;
 unsigned calibrations=0,statusCommands=0,restoredRegisters=0;
 uint8_t selectedRegister=0;
 std::vector<uint8_t> written;
 std::deque<int> incoming;
 void beginTransmission(uint8_t address){assert(address==0x38);written.clear();}
 size_t write(const uint8_t*data,size_t size){written.assign(data,data+size);return size;}
 int endTransmission(){
  if(nack)return 2;
  if(written.empty())return 0;
  if(written[0]==0x71){++statusCommands;return rejectStatusCommand?2:0;}
  if(written.size()==3&&written[0]==0xBE&&written[1]==0x08&&written[2]==0){
   if(rejectLegacyInit)return 2;
   calibrated=true;++calibrations;return 0;
  }
  if(written.size()==3&&(written[0]==0x1B||written[0]==0x1C||written[0]==0x1E)){
   if(!registerSupport)return 2;
   selectedRegister=written[0];return 0;
  }
  if(written.size()==3&&selectedRegister&&written[0]==(0xB0|selectedRegister)){
   if(++restoredRegisters==3){calibrated=true;fullStatus=true;}
   selectedRegister=0;return 0;
  }
  return 0;
 }
 uint8_t requestFrom(uint8_t address,uint8_t size){
  assert(address==0x38);incoming.clear();
  if(nack||shortRead)return 0;
  if(size==1){incoming.push_back((busy?0x80:0)|(calibrated?0x08:0)|(fullStatus?0x10:0));return 1;}
  if(size==3){for(int value:{0x00,0x12,0x34})incoming.push_back(value);return 3;}
  assert(size==7);
  for(int value:{0x08,0x80,0x00,0x06,0x00,0x00,corrupt?0xA7:0xA6})incoming.push_back(value);
  return size;
 }
 int read(){if(failByte||incoming.empty())return -1;int value=incoming.front();incoming.pop_front();return value;}
};
