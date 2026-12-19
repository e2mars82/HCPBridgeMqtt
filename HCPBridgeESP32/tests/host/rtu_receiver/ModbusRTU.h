#pragma once
#include <cstdint>
#include <cstdlib>
#include <vector>
#include <deque>
#include <functional>
#define MODBUSRTU_BROADCAST 0
#define MODBUSRTU_MAX_READ_US 100000UL
extern uint32_t mockMicros;
inline uint32_t micros() { mockMicros += 100; return mockMicros; }
inline uint32_t millis() { return mockMicros / 1000; }

struct Stream {
    std::deque<uint8_t> buffer;
    int failAfter = -1;
    int available() { return int(buffer.size()); }
    int read() {
        if (buffer.empty() || failAfter == 0) return -1;
        if (failAfter > 0) --failAfter;
        const int value = buffer.front(); buffer.pop_front(); return value;
    }
};
class Modbus {
public:
    enum ResultCode { REPLY_OFF = 0, EX_PASSTHROUGH = 0xE7, EX_FORCE_PROCESS = 0xE8 };
    struct frame_arg_t { uint8_t address; bool slave; };
};
class ModbusRTU : public Modbus {
protected:
    Stream *_port = nullptr;
    uint16_t _len = 0;
    uint8_t *_frame = nullptr;
    uint8_t address = 0, _slaveId = 2;
    uint32_t t = 0, _t = 1750;
    int _reply = EX_PASSTHROUGH;
    bool isMaster = false;
    uint8_t *_sentFrame = nullptr, *_data = nullptr;
    int _sentReg = 0;
    std::function<ResultCode(uint8_t*, uint8_t, void*)> _cbRaw;
    std::function<void(ResultCode, int, void*)> _cb;
    bool cleanup() { return false; }
    void masterPDU(uint8_t*, uint8_t*, int, uint8_t*) {}
    void slavePDU(uint8_t*) { ++processed; }
    void rawSend(uint8_t, uint8_t*, uint8_t) { ++replies; }
    uint16_t crc16(uint8_t address, uint8_t *data, uint8_t size) {
        uint16_t crc = 0xFFFF;
        for (unsigned i = 0; i <= size; ++i) {
            crc ^= i == 0 ? address : data[i - 1];
            for (int bit = 0; bit < 8; ++bit) crc = crc & 1 ? (crc >> 1) ^ 0xA001 : crc >> 1;
        }
        return uint16_t((crc << 8) | (crc >> 8));
    }
public:
    unsigned processed = 0, replies = 0;
    void begin(Stream *stream) { _port = stream; }
    virtual ~ModbusRTU() { free(_frame); }
};
