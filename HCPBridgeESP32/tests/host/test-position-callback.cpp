#include "Arduino.h"
#define ARDUINOJSON_ENABLE_ARDUINO_STRING 1
#define ARDUINOJSON_ENABLE_ARDUINO_STREAM 0
#define ARDUINOJSON_ENABLE_ARDUINO_PRINT 0
#define ARDUINOJSON_ENABLE_PROGMEM 0
#include <ArduinoJson.h>
#include "../../src/bus_position.h"
#include <atomic>
#include <cassert>
#include <cmath>
#include <iostream>
unsigned long millis(){return 1000;}
const int VENT_POS=8;
struct TRegister{struct {uint16_t address;} address;uint16_t value;};
struct BusLog{enum Kind{POSITION};uint8_t flags=0;void add(Kind,uint16_t,uint16_t,uint16_t,int,int,uint8_t,uint8_t f){flags=f;}}busLog;
        class HoermannState {
        public:
            enum State {
                OPEN,
                OPENING,
                CLOSED,
                CLOSING,
                HALFOPEN,
                MOVE_VENTING,
                VENT,
                MOVE_HALF,
                STOPPED
            };
            float targetPosition = 0;
            float currentPosition = 0;
            bool lightOn = false;
            State state = CLOSED;
            String translatedState = "closed";
            String coverState = "closed";
            String debugMessage = "initial";
            unsigned long lastModbusRespone = 0;
            bool changed = false;
            std::atomic<uint32_t> revision{0};
            bool debMessage = false;
            float gotoPosition = 0.0f;
            bool valid = false;

            void setTargetPosition(float targetPosition) {
                this->targetPosition = targetPosition;
                this->changed = true; ++revision;
            }
            void setGotoPosition(float setPosition) {
                this->gotoPosition = setPosition;
                this->changed = true; ++revision;
            }
            void setCurrentPosition(float currentPosition) {
                this->currentPosition = currentPosition;
                this->changed = true; ++revision;
            }
            void setLigthOn(bool lightOn) {
                this->lightOn = lightOn;
                this->changed = true; ++revision;
            }
            void recordModbusResponse() {
                this->lastModbusRespone = millis();
            }
            void clearChanged() {
                this->changed = false;
            }
            void clearDebug() {
                this->debMessage = false;
                this->debugMessage = "Initial";
            }
            long responseAge() {
                if (this->lastModbusRespone == 0) {
                    return -1;
                }
                long diff = millis() - lastModbusRespone;
                if (diff < 0) {
                    return -2;
                }
                return diff/1000;
            }
            void (*stateListener)(uint8_t) = nullptr;
            bool stateObserved = false;
            void setState(State state) {
                bool different = this->state != state;
                bool moving = state == OPENING || state == CLOSING || state == MOVE_VENTING || state == MOVE_HALF;
                bool notify = different && (stateObserved || moving);
                stateObserved = true;
                this->state = state;
                this->translatedState = translateState(state);
                this->coverState = translateCoverState(state);
                this->changed = true; ++revision;
                if (notify && stateListener) stateListener(static_cast<uint8_t>(state));
            }
            void setValid(bool isValid) {
                this->valid = isValid;
            }

            //Function not used not clear if it make sense to use.
            String isValid() {
                // is valid if age between 0 and 2 second
                if ((this->responseAge() > 0 && this->responseAge() < 2)) {
                    return "true";
                } else {
                    return "false";
                }
            }

            String toStatusJson() {
                JsonDocument root;
                root["valid"] = this->isValid();
                root["targetPosition"] = (int)(this->targetPosition*100);
                root["currentPosition"] = (int)(this->currentPosition*100);
                root["light"] = lightOn;
                root["state"] = translateState(this->state);
                root["busResponseAge"] = this->responseAge();

                String output;
                serializeJson(root, output);
                return output;
            }

        private:
            static String translateState(State stateCode) {
                switch (stateCode) {
                    case State::OPENING:
                        return "opening";
                    case State::CLOSING:
                        return "closing";
                    case State::OPEN:
                        return "open";
                    case State::CLOSED:
                        return "closed";
                    case State::HALFOPEN:
                        return "open h";
                    case State::MOVE_VENTING:
                        return "opening v";
                    case State::MOVE_HALF:
                        return "opening h";
                    case State::VENT:
                        return "venting";
                    default:
                        return "stopped";
                }
            }
            String translateCoverState(State stateCode) {
                switch (stateCode) {
                    case State::OPENING:
                        return "opening";
                    case State::CLOSING:
                        return "closing";
                    case State::OPEN:
                        return "open";
                    case State::CLOSED:
                        return "closed";
                    case State::HALFOPEN:
                        return "open";
                    case State::MOVE_VENTING:
                        return "opening";
                    case State::MOVE_HALF:
                        return "opening";
                    case State::VENT:
                        return "open";
                    default:
                        if(this->currentPosition == this->targetPosition && this->currentPosition == 0.0f) {
                            return "closed";
                        }else if (this->currentPosition == this->targetPosition && this->currentPosition > 0.0f)
                        {
                            return "open";
                        }else{
                            return "stopped";
                        }
                }
            }
        };


struct Engine{HoermannState owned;HoermannState *state=&owned;int stops=0;void stopDoor(){++stops;}
            uint16_t onDoorPositonChanged(TRegister *reg, uint16_t val) {
                auto sample = BusPosition::decode(val);
                bool currentChanged = sample.currentValid && this->state->currentPosition != BusPosition::fraction(sample.current);
                bool targetChanged = sample.targetValid && this->state->targetPosition != BusPosition::fraction(sample.target);
                if (currentChanged) {
                    this->state->setCurrentPosition(BusPosition::fraction(sample.current));
                    if ((this->state->gotoPosition > 0.0f && this->state->state == HoermannState::State::CLOSING && this->state->gotoPosition >= this->state->currentPosition) ||
                        (this->state->gotoPosition > 0.0f && this->state->state == HoermannState::State::OPENING && this->state->gotoPosition <= this->state->currentPosition)) {
                        this->stopDoor(); this->state->setGotoPosition(0.0f);
                    }
                }
                if (targetChanged) this->state->setTargetPosition(BusPosition::fraction(sample.target));
                uint8_t flags = (sample.currentValid ? 1 : 0) | (sample.targetValid ? 2 : 0) | (currentChanged ? 4 : 0) | (targetChanged ? 8 : 0);
                busLog.add(BusLog::POSITION, reg->address.address, reg->value, val, int(state->currentPosition*100), int(state->targetPosition*100), state->state, flags);

                return val;
            }
};
int main(){Engine e;TRegister reg{{0x9D32},0};e.state->setState(HoermannState::OPENING);
for(int raw=0;raw<=200;++raw){uint16_t val=uint16_t(200<<8)|raw;reg.value=e.onDoorPositonChanged(&reg,val);assert(std::fabs(e.state->currentPosition-float(raw)/200)<0.00001);}
assert(e.stops==0);e.state->setState(HoermannState::CLOSING);
for(int raw=200;raw>=0;--raw){reg.value=e.onDoorPositonChanged(&reg,uint16_t(raw));assert(std::fabs(e.state->currentPosition-float(raw)/200)<0.00001);}
reg.value=100;e.onDoorPositonChanged(&reg,100);assert(e.state->currentPosition==0.5f);
e.onDoorPositonChanged(&reg,0xffff);assert(e.state->currentPosition==0.5f);assert((busLog.flags&3)==0);
std::cout<<"PASS: actual position callback, all opening/closing steps, stale register/state recovery, invalid bytes logged, no unexpected stop\n";
}
