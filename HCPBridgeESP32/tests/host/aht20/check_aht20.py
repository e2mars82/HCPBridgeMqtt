from pathlib import Path
import subprocess
import tempfile
import os

project=Path(__file__).resolve().parents[3]
folder=Path(__file__).parent
header=(project/'src/sensor_manager.h').read_text(encoding='utf-8')
source=(project/'src/sensor_manager.cpp').read_text(encoding='utf-8')
def method(signature):
    start=source.index(signature)
    opening=source.index('{',start)
    depth=1;end=opening+1
    while depth:
        if source[end]=='{':depth+=1
        if source[end]=='}':depth-=1
        end+=1
    return source[start:end]
types=header[header.index('enum class SensorStatus'):header.index('// SensorManager Class')]
state=header[header.index('    // Sensor states'):header.index('    // Sensor hardware')]
values=header[header.index('    // Sensor values'):header.index('    bool _newSensorData')]
code='''#include "aht20_sensor.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <cassert>
uint32_t mockTime=0;
char* dtostrf(double value,int width,int precision,char* out){snprintf(out,16,"%*.*f",width,precision,value);return out;}
'''+types+'\nclass SensorManager {public: SensorData data;\n'+state+values+'''
void updateDataStrings();
bool hasTempSensor()const;
bool hasHumiditySensor()const;
bool hasPressureSensor()const;
};
'''+method('void SensorManager::updateDataStrings()')+'\n'+method('bool SensorManager::hasTempSensor()')+'\n'+method('bool SensorManager::hasHumiditySensor()')+'\n'+method('bool SensorManager::hasPressureSensor()')+r'''
int main(){
 {TwoWire bus;Aht20Sensor sensor;assert(sensor.begin(bus));assert(bus.statusCommands==0);}
 {TwoWire bus;bus.calibrated=false;bus.fullStatus=false;bus.rejectLegacyInit=true;
  Aht20Sensor sensor;assert(sensor.begin(bus));assert(bus.restoredRegisters==3);assert(sensor.errorText()[0]==0);
  float t,h;assert(sensor.read(t,h)&&std::abs(t-25)<0.01);}
 {TwoWire bus;bus.fullStatus=false;bus.registerSupport=false;Aht20Sensor sensor;
  assert(sensor.begin(bus));assert(sensor.errorText()[0]==0);}
 {TwoWire bus;bus.calibrated=false;bus.fullStatus=false;bus.rejectLegacyInit=true;bus.registerSupport=false;
  Aht20Sensor sensor;assert(!sensor.begin(bus));assert(std::strstr(sensor.errorText(),"calibration"));}

 {TwoWire bus;Aht20Sensor sensor;assert(sensor.begin(bus));float t=-99,h=-99;
  assert(sensor.read(t,h)&&std::abs(t-25)<0.01&&std::abs(h-50)<0.01);
  bus.corrupt=true;t=1;h=2;assert(!sensor.read(t,h)&&t==1&&h==2);
  bus.corrupt=false;bus.shortRead=true;assert(!sensor.read(t,h));
  bus.shortRead=false;bus.nack=true;assert(!sensor.read(t,h));}
 {TwoWire bus;bus.calibrated=false;Aht20Sensor sensor;assert(sensor.begin(bus));assert(bus.calibrations==1);}
 {TwoWire bus;bus.busy=true;Aht20Sensor sensor;uint32_t start=mockTime;assert(!sensor.begin(bus));assert(mockTime-start<=370);}
 {TwoWire bus;bus.failByte=true;Aht20Sensor sensor;assert(!sensor.begin(bus));}
 {mockTime=0xFFFFFF80U;TwoWire bus;bus.busy=true;Aht20Sensor sensor;uint32_t start=mockTime;assert(!sensor.begin(bus));assert(uint32_t(mockTime-start)<=370);}
 {SensorManager manager;manager._aht20Status=SensorStatus::ACTIVE;manager._aht20Temp=25;manager._aht20Hum=50;
  manager.updateDataStrings();assert(manager.hasTempSensor()&&manager.hasHumiditySensor()&&!manager.hasPressureSensor());
  assert(manager.data.fields[0].active&&manager.data.fields[1].active&&!manager.data.fields[2].active);
  assert(std::strcmp(manager.data.fields[0].value,"25.0")==0);
  manager._bmpStatus=SensorStatus::ACTIVE;manager._bmpTemp=21;manager._bmpPres=1013;
  manager.updateDataStrings();assert(manager.hasPressureSensor());
  assert(std::strcmp(manager.data.fields[0].value,"21.0")==0&&std::strcmp(manager.data.fields[1].value,"50.0")==0&&std::strcmp(manager.data.fields[2].value,"1013.0")==0);
  manager._bmeStatus=SensorStatus::ACTIVE;manager._bmeTemp=10;manager._bmeHum=90;manager._bmePres=1001;
  manager.updateDataStrings();assert(std::strcmp(manager.data.fields[0].value,"10.0")==0&&std::strcmp(manager.data.fields[1].value,"90.0")==0);
  manager._bmeStatus=manager._bmpStatus=SensorStatus::NOT_CONFIGURED;manager._aht20Status=SensorStatus::FAILED_DISABLED;
  manager.updateDataStrings();assert(manager.data.fields[0].failed&&manager.data.fields[1].failed&&!manager.data.fields[2].active);}
 std::cout<<"PASS: AHT20 decode, CRC rejection, NACK/short-read handling, calibration, bounded busy timeout, millis rollover, sensor field selection and failure flags\n";
}
'''
with tempfile.TemporaryDirectory() as temp:
    file=Path(temp)/'aht20.cpp';file.write_text(code,encoding='utf-8')
    exe=Path(temp)/'aht20.exe'
    compiler=os.environ.get('CXX','g++')
    subprocess.run([compiler,'-std=c++11','-static','-I'+str(folder),'-I'+str(project/'src'),str(file),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True,timeout=5)
