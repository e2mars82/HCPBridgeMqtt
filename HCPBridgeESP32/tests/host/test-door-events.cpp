#include "Arduino.h"
#define ARDUINOJSON_ENABLE_ARDUINO_STRING 1
#define ARDUINOJSON_ENABLE_ARDUINO_STREAM 0
#define ARDUINOJSON_ENABLE_ARDUINO_PRINT 0
#define ARDUINOJSON_ENABLE_PROGMEM 0
#include <ArduinoJson.h>
#include <vector>
#include <atomic>
#include <cassert>
#include <iostream>
unsigned long millis(){return 1000;}
const int VENT_POS = 8;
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
                // Fresh responses have age zero and must be accepted.
                long age = this->responseAge();
                if (this->valid && age >= 0 && age < 3) {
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

std::vector<uint8_t> captured;
void record(uint8_t state){captured.push_back(state);}
int main(){
    HoermannState s; s.stateListener=record;
    s.recordModbusResponse();s.setValid(true);assert(s.isValid()=="true");
    s.setState(HoermannState::CLOSED); assert(captured.empty());
    s.setState(HoermannState::OPENING); s.setState(HoermannState::OPENING);
    s.setState(HoermannState::OPEN); s.setState(HoermannState::CLOSING); s.setState(HoermannState::CLOSED);
    assert(captured.size()==4); assert(captured[0]==HoermannState::OPENING); assert(captured[3]==HoermannState::CLOSED);
    captured.clear(); HoermannState bootOpen; bootOpen.stateListener=record; bootOpen.setState(HoermannState::OPEN); assert(captured.empty());
    HoermannState bootMoving; bootMoving.stateListener=record; bootMoving.setState(HoermannState::OPENING); assert(captured.size()==1);
    std::cout<<"PASS: actual HoermannState transition observer, duplicate suppression, first moving state, initial static baseline, rapid transitions retained while consumer waits\n";
}
