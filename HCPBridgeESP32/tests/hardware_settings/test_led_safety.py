"""Check real LED-test method bodies with a fake UART."""
from pathlib import Path
import os, subprocess, tempfile
root=Path(__file__).resolve().parents[2]
source=(root/'src/hoermann.h').read_text(encoding='utf-8')
def method(signature):
 start=source.index(signature); opening=source.index('{',start); depth=1; end=opening+1
 while depth:
  if source[end]=='{':depth+=1
  if source[end]=='}':depth-=1
  end+=1
 return source[start:end]
fields=source[source.index('enum LedState'):source.index('            void processLedTest()')]
program=r"""
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <cassert>
#include <iostream>
using String=std::string;
uint32_t now=100;
uint32_t millis(){return now;}
void *modBusTask=reinterpret_cast<void*>(1);
struct FakeSerial {
 unsigned pending=0,sent=0;
 bool failWrite=false;
 int available(){return pending;}
 size_t write(const uint8_t *data,size_t size){
  for(unsigned i=0;i<size;++i)assert(data[i]==0x55);
  if(failWrite)return 0;
  sent+=size;return size;
 }
 void flush(){}
} RS485;
struct FakeState {long age=-1;long responseAge(){return age;}};
struct FakeMb {struct {std::atomic<uint32_t> completed{1},completedMs{100},bytes{0};}diagnostics;};
struct Engine {
 FakeMb mb;FakeState data;FakeState *state=&data;
"""
program+=fields+'\n'+method('bool busConnected() const')+'\n'+method('String requestLedTest()')+'\n'+method('void processLedTest()')
program+=r"""
};
void reset(){RS485=FakeSerial{};now=100;modBusTask=reinterpret_cast<void*>(1);}
int main(){
 {reset();Engine e;e.data.age=0;assert(!e.requestLedTest().empty());assert(RS485.sent==0);}
 {reset();Engine e;assert(e.requestLedTest().empty());e.data.age=0;e.processLedTest();assert(e.ledTestState==Engine::LedBlocked&&RS485.sent==0);}
 {reset();Engine e;assert(e.requestLedTest().empty());assert(!e.requestLedTest().empty());e.processLedTest();assert(RS485.sent==64);e.data.age=0;now+=250;e.processLedTest();assert(e.ledTestState==Engine::LedBlocked&&RS485.sent==64);}
 {reset();Engine e;assert(e.requestLedTest().empty());e.processLedTest();e.mb.diagnostics.bytes=8;now+=250;e.processLedTest();assert(e.ledTestState==Engine::LedBlocked&&RS485.sent==64&&e.ledTestRxBytes==8);}
 {reset();Engine e;assert(e.requestLedTest().empty());RS485.pending=1;e.processLedTest();assert(e.ledTestState==Engine::LedBlocked&&RS485.sent==0);}
 {reset();Engine e;e.mb.diagnostics.completed=0;assert(!e.requestLedTest().empty());}
 {reset();Engine e;assert(e.requestLedTest().empty());RS485.failWrite=true;e.processLedTest();assert(e.ledTestState==Engine::LedError);}
 {reset();Engine e;assert(e.requestLedTest().empty());for(now=100;now<=3100;now+=25)e.processLedTest();assert(e.ledTestState==Engine::LedDone&&RS485.sent==768&&e.ledTestBytes==768);}
 {reset();Engine e;const uint32_t start=0xFFFFFF80U;now=start;e.mb.diagnostics.completedMs=now;assert(e.requestLedTest().empty());for(uint32_t elapsed=0;elapsed<=3000;elapsed+=25){now=start+elapsed;e.processLedTest();}assert(e.ledTestState==Engine::LedDone&&RS485.sent==768);}
 std::cout<<"PASS: bus lock, queued race, reconnect/RX abort, repeated start, UART failure, duration and millis rollover\n";
}
"""
compiler=os.environ.get('CXX','g++')
with tempfile.TemporaryDirectory() as temp:
 file=Path(temp)/'test_led.cpp';binary=Path(temp)/'test_led.exe'
 file.write_text(program,encoding='utf-8')
 subprocess.run([compiler,'-std=c++11','-static',str(file),'-o',str(binary)],check=True)
 subprocess.run([str(binary)],check=True,timeout=5)
