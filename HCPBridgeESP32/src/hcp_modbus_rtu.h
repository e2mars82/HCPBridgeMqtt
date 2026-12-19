#pragma once
#include <ModbusRTU.h>
#include <atomic>
#include <cstdlib>

// Slave receiver adapted from emelianov/modbus-esp8266 4.1.0, ModbusRTU.cpp.
// Copyright (C) 2019-2022 Alexander Emelianov. BSD-3-Clause, see
// licenses/modbus-esp8266-BSD.txt. Keep reception bounded even after noise or
// a UART backlog. The upstream register/protocol implementation is reused.
class HcpModbusRTU : public ModbusRTU {
public:
    struct Counters {
        std::atomic<uint32_t> calls{0}, completed{0}, startedMs{0}, completedMs{0};
        std::atomic<uint32_t> bytes{0}, lastByteMs{0}, frames{0}, crcErrors{0};
        std::atomic<uint32_t> shortFrames{0}, oversizedFrames{0}, foreignFrames{0};
        std::atomic<uint32_t> readErrors{0}, allocationErrors{0};
    } diagnostics;

    void task() {
        diagnostics.startedMs.store(millis());
        ++diagnostics.calls;
        struct Completion {
            Counters &value;
            ~Completion() { value.completedMs.store(millis()); ++value.completed; }
        } completion{diagnostics};

        const int available = _port->available();
        if (available > _len) {
            _len = available;
            t = micros();
        }
        if (!_len) return;

        const uint32_t started = micros();
        while (uint32_t(micros() - t) < _t) {
            const int pending = _port->available();
            if (pending > _len) { _len = pending; t = micros(); }
            if (_len > 256) { discardOversize(); return; }
            if (uint32_t(micros() - started) > MODBUSRTU_MAX_READ_US) return;
        }

        // RTU ADU = address + at least one function byte + two CRC bytes.
        // _len is uint16_t in upstream; never use uint8_t loop counters here.
        if (_len > 256) { discardOversize(); return; }
        if (_len < 4) {
            ++diagnostics.shortFrames;
            discard(_len);
            return;
        }

        const int first = readByte();
        if (first < 0) { ++diagnostics.readErrors; _len = 0; return; }
        address = uint8_t(first);
        --_len;
        const bool ours = address == MODBUSRTU_BROADCAST || address == _slaveId;
        if (!ours && !_cbRaw) {
            ++diagnostics.foreignFrames;
            discard(_len);
            return;
        }

        free(_frame);
        _frame = static_cast<uint8_t*>(malloc(_len));
        if (!_frame) { ++diagnostics.allocationErrors; discard(_len); return; }
        for (uint16_t index = 0; index < _len; ++index) {
            const int byte = readByte();
            if (byte < 0) { ++diagnostics.readErrors; releaseFrame(); return; }
            _frame[index] = uint8_t(byte);
        }

        const uint16_t receivedCrc = (uint16_t(_frame[_len - 2]) << 8) | _frame[_len - 1];
        _len -= 2;
        if (receivedCrc != crc16(address, _frame, uint8_t(_len))) {
            ++diagnostics.crcErrors;
            releaseFrame();
            return;
        }
        ++diagnostics.frames;
        _reply = EX_PASSTHROUGH;
        if (_cbRaw) {
            frame_arg_t header{address, true};
            _reply = _cbRaw(_frame, uint8_t(_len), &header);
        }
        if ((!ours && _reply != EX_FORCE_PROCESS) ||
            (_reply != EX_PASSTHROUGH && _reply != EX_FORCE_PROCESS)) {
            releaseFrame();
            return;
        }

        if (!validPduLength()) {
            ++diagnostics.shortFrames;
            releaseFrame();
            return;
        }
        slavePDU(_frame);
        if (address == MODBUSRTU_BROADCAST) _reply = Modbus::REPLY_OFF;
        if (_reply != Modbus::REPLY_OFF) rawSend(address, _frame, uint8_t(_len));
        releaseFrame();
    }

private:
    bool validPduLength() const {
        // Upstream slavePDU reads its first five bytes before switching on FC.
        if (_len < 5) return false;
        switch (_frame[0]) {
            case 15: // multiple coils
            case 16: // multiple registers (HCP broadcasts)
                return _len >= 6 && _len == 6U + _frame[5];
            case 23: // read/write registers (HCP scan and command polling)
                return _len >= 10 && _len == 10U + _frame[9];
            case 20: // file read/write extensions, if enabled in upstream
            case 21:
                return _len == 2U + _frame[1];
            case 22:
                return _len == 7;
            default:
                return true;
        }
    }
    int readByte() {
        const int value = _port->read();
        if (value >= 0) {
            ++diagnostics.bytes;
            diagnostics.lastByteMs.store(millis());
        }
        return value;
    }
    void releaseFrame() {
        free(_frame);
        _frame = nullptr;
        _len = 0;
    }
    void discard(uint16_t count) {
        for (uint16_t index = 0; index < count; ++index) if (readByte() < 0) break;
        _len = 0;
    }
    void discardOversize() {
        ++diagnostics.oversizedFrames;
        // Only drain the captured backlog, so a noisy line cannot trap us here.
        discard(_len);
    }
};
