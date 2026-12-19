#ifndef HOERMANN_H_
    #define HOERMANN_H_
        #define MODBUSRTU_DEBUG 1

        #include <Arduino.h>
        #include <Stream.h>
        #include "ArduinoJson.h"
        #include "hcp_modbus_rtu.h"
#include "bus_log.h"
#include "bus_position.h"
#include <atomic>
        
        #include "preferences_handler.h"
        #define SLAVE_ID 2
        #define SIMULATEKEYPRESSDELAYMS 100
        #define DEADREPORTTIMEOUT 60000

        #define RS485 Serial2

        // workaround as my Supramatic did not Report the Status 0x0A when it's en vent Position
        // When the door is at position 0x08 and not moving Status get changed to Ventig.
        #define VENT_POS 0x08

        static const char *TAG_HCI = "HCI-BUS";

        inline int rs485_pin_txd = 0;
        inline int rs485_pin_rxd = 0;

        inline TaskHandle_t modBusTask;
        void modbusServeTask(void *parameter);

        class HoermannCommand {
        public:
            static const HoermannCommand STARTOPENDOOR;
            static const HoermannCommand STARTCLOSEDOOR;
            static const HoermannCommand STARTSTOPDOOR;
            static const HoermannCommand STARTOPENDOORHALF;
            static const HoermannCommand STARTVENTPOSITION;
            static const HoermannCommand STARTTOGGLELAMP;
            static const HoermannCommand WAITING;

        public:
            uint16_t commandRegPlus2Value;
            uint16_t commandEndPlus2Value;
            uint16_t commandRegPlus3Value;
            uint16_t commandEndPlus3Value;

        private:
            HoermannCommand(
                uint16_t commandRegPlus2Value,
                uint16_t commandEndPlus2Value,
                uint16_t commandRegPlus3Value,
                uint16_t commandEndPlus3Value) {
                this->commandRegPlus2Value = commandRegPlus2Value;
                this->commandEndPlus2Value = commandEndPlus2Value;
                this->commandRegPlus3Value = commandRegPlus3Value;
                this->commandEndPlus3Value = commandEndPlus3Value;
            }
        };

        // arg1,arg4> command start value
        // arg2,arg5> command end   value
        inline const HoermannCommand HoermannCommand::STARTOPENDOOR = HoermannCommand(0x0210, 0x0110, 0x0000, 0x0000);  // Typo 0201
        inline const HoermannCommand HoermannCommand::STARTCLOSEDOOR = HoermannCommand(0x0220, 0x0120, 0x0000, 0x0000);
        inline const HoermannCommand HoermannCommand::STARTSTOPDOOR = HoermannCommand(0x0240, 0x0140, 0x0000, 0x0000);
        inline const HoermannCommand HoermannCommand::STARTOPENDOORHALF = HoermannCommand(0x0200, 0x0100, 0x0400, 0x0400);
        inline const HoermannCommand HoermannCommand::STARTVENTPOSITION = HoermannCommand(0x0200, 0x0100, 0x4000, 0x4000);
        inline const HoermannCommand HoermannCommand::STARTTOGGLELAMP = HoermannCommand(0x0100, 0x0800, 0x0200, 0x0200);
        inline const HoermannCommand HoermannCommand::WAITING = HoermannCommand(0x0000, 0x0000, 0x0000, 0x0000);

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

        class HoermannGarageEngine {
        private:
            Preferences *localPrefs = nullptr;
        public:
            HoermannState *state = new HoermannState();
            HoermannGarageEngine(){};

            void setup(Preferences* prefs) {
                localPrefs = prefs;
                rs485_pin_txd = localPrefs->getInt(preference_rs485_txd);
                rs485_pin_rxd = localPrefs->getInt(preference_rs485_rxd);
                RS485.begin(57600, SERIAL_8E1, rs485_pin_rxd, rs485_pin_txd);
                RS485.onReceiveError([this](hardwareSerial_error_t error) {
                    if (error == UART_BUFFER_FULL_ERROR || error == UART_FIFO_OVF_ERROR) ++uartOverflows;
                    else if (error == UART_PARITY_ERROR) ++uartParityErrors;
                    else if (error == UART_FRAME_ERROR) ++uartFrameErrors;
                });
                mb.begin(&RS485);
                mb.slave(SLAVE_ID);

                // Required for Write
                mb.addHreg(0x9C41, 0, 0x03);  // Commands
                mb.addHreg(0x9D31, 0, 0x09);  // Broadcast
                // For Read
                mb.addHreg(0x9CB9, 0, 0x08);  // Internal State (e.g. Button Pressed)

                // on Request - Clear/Calc Response data
                mb.onRequest([this](Modbus::FunctionCode fc, const Modbus::RequestData data) -> Modbus::ResultCode { return this->onRequest(fc, data); });

                // On Write (update counter in Read Registers)
                mb.onSet(
                    HREG(0x9C41 + 0), [this](TRegister *reg, uint16_t val) -> uint16_t { return this->onCounterWrite(reg, val); },
                    0x01);
                // Broadcast Changes
                mb.onSet(
                    HREG(0x9D31 + 2), [this](TRegister *reg, uint16_t val) -> uint16_t { return this->onCurrentStateChanged(reg, val); },
                    0x01);
                mb.onSet(
                    HREG(0x9D31 + 1), [this](TRegister *reg, uint16_t val) -> uint16_t { return this->onDoorPositonChanged(reg, val); },
                    0x01);
                mb.onSet(
                    HREG(0x9D31 + 6), [this](TRegister *reg, uint16_t val) -> uint16_t { return this->onLampState(reg, val); },
                    0x01);
                // Capture changed status registers that do not yet have a decoder.
                mb.onSet(HREG(0x9D31), [this](TRegister *reg, uint16_t value) -> uint16_t {
                    uint16_t address = reg->address.address;
                    if (address != 0x9D32 && address != 0x9D33 && address != 0x9D37 && reg->value != value)
                        busLog.add(BusLog::REGISTER, address, reg->value, value, int(state->currentPosition*100), int(state->targetPosition*100), state->state);
                    return value;
                }, 0x09);

                // Register tables and callbacks must be complete before the
                // receiver can invoke them from the other core.
                const BaseType_t created = xTaskCreatePinnedToCore(
                    modbusServeTask, "ModBusTask", 10000, nullptr,
                    configMAX_PRIORITIES - 1, &modBusTask, 1);
                if (created != pdPASS) {
                    modBusTask = nullptr;
                    busLog.add(BusLog::BUS_TASK_ERROR, 0, 0, 0, 0, 0, state->state);
                }
            }

            void handleModbus() {
                mb.task();
                processLedTest();
                const long age = state->responseAge();
                const bool present = age >= 0 && age < 3;
                if (present != busWasPresent) {
                    busWasPresent = present;
                    busLog.add(present ? BusLog::BUS_RESTORED : BusLog::BUS_LOST,
                        0, 0, 0, int(state->currentPosition * 100),
                        int(state->targetPosition * 100), state->state);
                    if (!present) state->setValid(false);
                    ++state->revision;
                }
            }

            bool busConnected() const {
                const long age = state->responseAge();
                return age >= 0 && age < 3;
            }

            String requestLedTest() {
                if (busConnected()) return "Test gesperrt: BUS verbunden.";
                const auto &receiver = mb.diagnostics;
                if (!modBusTask || !receiver.completed.load() ||
                    uint32_t(millis() - receiver.completedMs.load()) > 1000)
                    return "Bus-Aufgabe nicht bereit.";
                uint8_t previous = ledTestState.load();
                if (previous == LedQueued || previous == LedRunning ||
                    !ledTestState.compare_exchange_strong(previous, LedQueued))
                    return "LED-Test läuft bereits.";
                return "";
            }

            void ledTestStatus(JsonDocument &out) const {
                const uint8_t value = ledTestState.load();
                static const char *names[] = {"idle","queued","running","done","blocked","error"};
                out["state"] = names[value];
                out["busConnected"] = busConnected();
                out["txPin"] = rs485_pin_txd;
                out["rxPin"] = rs485_pin_rxd;
                out["txBytes"] = ledTestBytes.load();
                out["rxBytes"] = ledTestRxBytes.load();
                out["durationMs"] = 3000;
            }

            void receiverStatus(JsonDocument &out) const {
                const auto &d = mb.diagnostics;
                const uint32_t now = millis();
                const uint32_t calls = d.calls.load(), completed = d.completed.load();
                const uint32_t bytes = d.bytes.load();
                const uint32_t started = d.startedMs.load(), finished = d.completedMs.load();
                JsonObject receiver = out["receiver"].to<JsonObject>();
                receiver["taskCreated"] = modBusTask != nullptr;
                receiver["ledTestActive"] = ledTestState.load() == LedRunning;
                receiver["taskCalls"] = calls;
                receiver["taskCompleted"] = completed;
                receiver["taskBusy"] = calls != completed;
                if (calls) receiver["taskStartedAgeMs"] = uint32_t(now - started);
                if (completed) receiver["taskCompletedAgeMs"] = uint32_t(now - finished);
                receiver["bytes"] = bytes;
                if (bytes) receiver["lastByteAgeMs"] = uint32_t(now - d.lastByteMs.load());
                receiver["frames"] = d.frames.load();
                receiver["crcErrors"] = d.crcErrors.load();
                receiver["shortFrames"] = d.shortFrames.load();
                receiver["oversizedFrames"] = d.oversizedFrames.load();
                receiver["foreignFrames"] = d.foreignFrames.load();
                receiver["readErrors"] = d.readErrors.load();
                receiver["allocationErrors"] = d.allocationErrors.load();
                receiver["uartOverflows"] = uartOverflows.load();
                receiver["uartParityErrors"] = uartParityErrors.load();
                receiver["uartFrameErrors"] = uartFrameErrors.load();
            }

            /**
             * Initialize Response Registers per Request
             */
            Modbus::ResultCode onRequest(Modbus::FunctionCode fc, const Modbus::RequestData data) {
                this->state->recordModbusResponse();
                static uint32_t lastRequestLog = 0;
                if (millis() - lastRequestLog >= 1000) {
                    lastRequestLog = millis();
                    busLog.add(BusLog::REQUEST, data.reg.address, 0, 0, int(state->currentPosition*100), int(state->targetPosition*100), state->state, 0, uint8_t(fc), data.regCount);
                }

                // Command Requst (Internal State representation)
                if (fc == Modbus::FC_READWRITE_REGS && data.regWrite.address == 0x9C41 && data.regWriteCount == 0x02 && data.regRead.address == 0x9CB9 && data.regReadCount == 0x08) {
                    mb.Reg(HREG(0x9CB9 + 0), (uint16_t)0x0000);
                    mb.Reg(HREG(0x9CB9 + 1), (uint16_t)0x0001);
                    setCommandValuesToRead();
                    // mb.Reg(HREG(0x9CB9+2),(uint16_t)0x0000);
                    // mb.Reg(HREG(0x9CB9+3),(uint16_t)0x0000);
                    mb.Reg(HREG(0x9CB9 + 4), (uint16_t)0x0000);
                    mb.Reg(HREG(0x9CB9 + 5), (uint16_t)0x0000);
                    mb.Reg(HREG(0x9CB9 + 6), (uint16_t)0x0000);
                    mb.Reg(HREG(0x9CB9 + 7), (uint16_t)0x0000);
                }
                // Empty Command Requst
                else if (fc == Modbus::FC_READWRITE_REGS && data.regWrite.address == 0x9C41 && data.regWriteCount == 0x02 && data.regRead.address == 0x9CB9 && data.regReadCount == 0x02) {
                    mb.Reg(HREG(0x9CB9 + 0), (uint16_t)0x0004);
                    mb.Reg(HREG(0x9CB9 + 1), (uint16_t)0x0000);
                    ESP_LOGD(TAG_HCI, "executing empty command");
                }
                // BusScan
                else if (fc == Modbus::FC_READWRITE_REGS && data.regWrite.address == 0x9C41 && data.regWriteCount == 0x03 && data.regRead.address == 0x9CB9 && data.regReadCount == 0x05) {
                    ESP_LOGD(TAG_HCI, "executing busscan");
                    mb.Reg(HREG(0x9CB9 + 0), (uint16_t)0x0000);
                    mb.Reg(HREG(0x9CB9 + 1), (uint16_t)0x0005);
                    mb.Reg(HREG(0x9CB9 + 2), (uint16_t)0x0430);
                    mb.Reg(HREG(0x9CB9 + 3), (uint16_t)0x10ff);
                    mb.Reg(HREG(0x9CB9 + 4), (uint16_t)0xa845);
                } else if (fc == Modbus::FC_WRITE_REGS && data.reg.address == 0x9D31) {
                    // ESP_LOGD("ON_REQ", "on Status Update (cnt: %d)",data.regCount);
                } else {
                    this->state->debugMessage = "unknown function code fc=" + fc;
                    this->state->debMessage = true;
                    ESP_LOGW(TAG_HCI, "unknown function code fc=%x", fc);
                }
                this->state->setValid(true);
                return Modbus::EX_SUCCESS;
            }

            /**
             * Set the values of the next command to be read from registers
             */
            void setCommandValuesToRead() {
                uint16_t regPlug2Value = 0x0000;
                uint16_t regPlug3Value = 0x0000;

                // Command was set
                if (nextCommand != nullptr) {
                    // But not yet sent
                    if (commandWrittenOn == 0) {
                        // Send it
                        regPlug2Value = nextCommand->commandRegPlus2Value;
                        regPlug3Value = nextCommand->commandRegPlus3Value;
                        ESP_LOGI(TAG_HCI, "command start %x %x", regPlug2Value, regPlug3Value);
                        commandWrittenOn = millis();
                        // It was written and it can be cleared
                    } else if (commandWrittenOn != 0 && (commandWrittenOn + SIMULATEKEYPRESSDELAYMS) < millis()) {
                        regPlug2Value = nextCommand->commandEndPlus2Value;
                        regPlug3Value = nextCommand->commandEndPlus3Value;
                        ESP_LOGI(TAG_HCI, "command dispose %x %x", regPlug2Value, regPlug3Value);
                        // Reset Variables
                        commandWrittenOn = 0;
                        nextCommand = nullptr;
                    }
                }
                mb.Reg(HREG(0x9CB9 + 2), regPlug2Value);
                mb.Reg(HREG(0x9CB9 + 3), regPlug3Value);
            }

            /**
             * Write on 0x9D31+1 , byte1: target, byte2: current
             */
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
            /**
             * Write on 0x9D31+2 , byte1: current state
             */
            uint16_t onCurrentStateChanged(TRegister *reg, uint16_t val) {
                // on First Byte changed
                if (((reg->value & 0xFF00) != (val & 0xFF00))) {
                    ESP_LOGI(TAG_HCI, "onCurrentStateChanged. address=%x, value=%x (actual: %x)", reg->address.address, val, (val & 0xFF00) >> 8);

                    switch ((val & 0xFF00) >> 8) {
                        case 0x1:
                            this->state->setState(HoermannState::State::OPENING);
                            break;
                        case 0x2:
                            this->state->setState(HoermannState::State::CLOSING);
                            break;
                        case 0x20:
                            this->state->setState(HoermannState::State::OPEN);
                            break;
                        case 0x40:
                            this->state->setState(HoermannState::State::CLOSED);
                            break;
                        case 0x80:
                            this->state->setState(HoermannState::State::HALFOPEN);
                            break;
                        case 0x09:
                            this->state->setState(HoermannState::State::MOVE_VENTING);
                            break;
                        case 0x05:
                            this->state->setState(HoermannState::State::MOVE_HALF);
                            break;
                        case 0x0A:
                            this->state->setState(HoermannState::State::VENT);
                            break;
                        case 0x00:
                            if (this->state->currentPosition == this->state->targetPosition && (int)(this->state->currentPosition*200) == VENT_POS) {
                                this->state->setState(HoermannState::State::VENT);
                            } else {
                                this->state->setState(HoermannState::State::STOPPED);
                            }
                            break;
                        default:
                            busLog.add(BusLog::UNKNOWN_STATE, reg->address.address, reg->value, val, int(state->currentPosition*100), int(state->targetPosition*100), state->state);
                            ESP_LOGW(TAG_HCI, "unknown State %x", (val & 0xFF00) >> 8);
                    }
                    busLog.add(BusLog::STATE, reg->address.address, reg->value, val, int(state->currentPosition*100), int(state->targetPosition*100), state->state);
                }
                return val;
            }

            /**
             * Write on 0x9D31+6 , byte2: Lamp State
             */
            uint16_t onLampState(TRegister *reg, uint16_t val) {
                // On second byte changed
                if ((reg->value & 0x00FF) != (val & 0x00FF)) {
                    ESP_LOGI(TAG_HCI, "onLampState. address=%x, value=%x", reg->address.address, val);
                    // 14 .. from docs (a indicator for automatic state maby?)
                    // 10 .. on after turn on
                    // 04 .. shut down after inactivy
                    // 00 .. off after turn off
                    this->state->setLigthOn((val & 0x00FF) == 0x14 || (val & 0x00FF) == 0x10);
                    busLog.add(BusLog::LAMP, reg->address.address, reg->value, val, int(state->currentPosition*100), int(state->targetPosition*100), state->state);
                }
                return val;
            }

            /**
             * Write on 0x9C41 , byte1: counter, byte2: command
             */
            uint16_t onCounterWrite(TRegister *reg, uint16_t val) {
                uint16_t counter = val & 0xFF00;
                uint16_t command = (val & 0x00FF) << 8;
                mb.Reg(HREG(0x9CB9 + 0), mb.Reg(HREG(0x9CB9 + 0)) | counter);
                mb.Reg(HREG(0x9CB9 + 1), mb.Reg(HREG(0x9CB9 + 1)) | command);
                return val;
            }

            /**
             * Helper to set next Command and *not* skip Current Command before end was sent
             */
            void setCommand(bool cond, const HoermannCommand *command) {
                const uint8_t test = ledTestState.load();
                if (test == LedQueued || test == LedRunning) return;
                if (cond) {
                    if (nextCommand != nullptr) {
                        ESP_LOGW(TAG_HCI, "Last Command was not yet fetched by modbus!");
                    } else {
                        nextCommand = command;
                    }
                }
            }

            /**
             * Control Functions
             */
            void stopDoor() {
                setCommand(this->state->state == HoermannState::State::CLOSING || this->state->state == HoermannState::State::OPENING, &HoermannCommand::STARTSTOPDOOR);
            }
            void closeDoor() {
                if (this->state->state != HoermannState::State::CLOSING) {
                    setCommand(true, &HoermannCommand::STARTCLOSEDOOR);
                }
            }
            void openDoor() {
                if (this->state->state != HoermannState::State::OPENING) {
                    setCommand(true, &HoermannCommand::STARTOPENDOOR);
                }
            }
            void toogleDoor() {
                setCommand(this->state->currentPosition < 1, &HoermannCommand::STARTOPENDOOR);
                setCommand(this->state->currentPosition >= 1, &HoermannCommand::STARTCLOSEDOOR);
            }
            void halfPositionDoor() {
                setCommand(true, &HoermannCommand::STARTOPENDOORHALF);
            }
            void ventilationPositionDoor() {
                setCommand(true, &HoermannCommand::STARTVENTPOSITION);
            }
            void turnLight(bool on) {
                setCommand((on && !this->state->lightOn) || (!on && this->state->lightOn), &HoermannCommand::STARTTOGGLELAMP);
            }
            void toogleLight() {
                setCommand(true, &HoermannCommand::STARTTOGGLELAMP);
            }
            void setPosition(int setPosition) {
                // First and last movement segments seem a bit inconsistent on Promatic4, so it's better to leave it to fully open or close.
                if (setPosition <= 5)
                    closeDoor();
                else if (setPosition >= 95)
                    openDoor();
                else if ((setPosition > 5) && (setPosition < 95)) {
                    this->state->setGotoPosition(static_cast<float>(setPosition)/100.0f);
                    setCommand(this->state->currentPosition < this->state->gotoPosition, &HoermannCommand::STARTOPENDOOR);
                    setCommand(this->state->currentPosition > this->state->gotoPosition, &HoermannCommand::STARTCLOSEDOOR);
                }
            }

        private:
            enum LedState : uint8_t { LedIdle, LedQueued, LedRunning, LedDone, LedBlocked, LedError };
            std::atomic<uint8_t> ledTestState{LedIdle};
            std::atomic<uint32_t> ledTestBytes{0}, ledTestRxBytes{0};
            uint32_t ledTestStarted = 0, ledNextPulse = 0, ledRxBaseline = 0;

            void processLedTest() {
                uint8_t test = ledTestState.load();
                if (test != LedQueued && test != LedRunning) return;
                const uint32_t now = millis();
                if (test == LedQueued) {
                    ledTestBytes.store(0);
                    ledTestRxBytes.store(0);
                    // Repeat the connection check in the UART-owning task.
                    if (busConnected() || RS485.available()) {
                        ledTestState.store(LedBlocked);
                        return;
                    }
                    ledRxBaseline = mb.diagnostics.bytes.load();
                    ledTestStarted = ledNextPulse = now;
                    ledTestState.store(LedRunning);
                }
                const uint32_t received = mb.diagnostics.bytes.load() - ledRxBaseline;
                ledTestRxBytes.store(received);
                // Abort before another pulse if traffic or converter echo arrives.
                if (busConnected() || received || RS485.available()) {
                    ledTestState.store(LedBlocked);
                    return;
                }
                if (uint32_t(now - ledTestStarted) >= 3000) {
                    ledTestState.store(LedDone);
                    return;
                }
                if (int32_t(now - ledNextPulse) < 0) return;
                uint8_t pattern[64];
                memset(pattern, 0x55, sizeof(pattern));
                const size_t sent = RS485.write(pattern, sizeof(pattern));
                RS485.flush();
                ledTestBytes.fetch_add(sent);
                ledNextPulse = now + 250;
                if (sent != sizeof(pattern)) ledTestState.store(LedError);
            }

            std::atomic<uint32_t> uartOverflows{0}, uartParityErrors{0}, uartFrameErrors{0};
            bool busWasPresent = false;
            HcpModbusRTU mb;                                  // ModbusRTU instance, the man behind the curtain
            const HoermannCommand *nextCommand = nullptr;  // Next Command to transmit
            unsigned long commandWrittenOn = 0;            // When was last command written (wait 100ms before end of command is transmitted)
        };

        inline HoermannGarageEngine *hoermannEngine = new HoermannGarageEngine();

        inline void DelayHandler(void) {
            hoermannEngine->handleModbus();
        }

        inline void modbusServeTask(void *parameter) {
            while (true) {
                hoermannEngine->handleModbus();
                vTaskDelay(1);
            }
            vTaskDelete(NULL);
        }
#endif
