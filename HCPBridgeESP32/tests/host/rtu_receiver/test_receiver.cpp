#include "hcp_modbus_rtu.h"
#include <cassert>
#include <iostream>
#include <string>
uint32_t mockMicros = 1000;

class UnpatchedModbusRTU : public ModbusRTU { public: void task(); };
#include "upstream_task.inc"

static std::vector<uint8_t> frame(uint8_t address = 2, size_t size = 8) {
    std::vector<uint8_t> data(size, 0);
    data[0] = address; data[1] = 3;
    if (size >= 8) data[5] = 1;
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < size - 2; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) crc = crc & 1 ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
    data[size - 2] = crc & 255; data[size - 1] = crc >> 8;
    return data;
}
static void push(Stream &stream, const std::vector<uint8_t> &data) {
    stream.buffer.insert(stream.buffer.end(), data.begin(), data.end());
}
int main(int argc, char**) {
    Stream stream;
    if (argc > 1) {
        UnpatchedModbusRTU receiver; receiver.begin(&stream);
        push(stream, std::vector<uint8_t>(300, 9));
        receiver.task(); // The original uint8_t drain loop never terminates.
        return 1;
    }
    HcpModbusRTU receiver; receiver.begin(&stream);
    push(stream, frame()); receiver.task();
    assert(receiver.processed == 1 && receiver.replies == 1);
    for (unsigned size = 1; size < 4; ++size) {
        push(stream, std::vector<uint8_t>(size, 2)); receiver.task();
        assert(stream.available() == 0);
    }
    assert(receiver.diagnostics.shortFrames == 3 && receiver.processed == 1);
    push(stream, frame(2, 4)); receiver.task(); // CRC-valid but no register fields
    assert(receiver.diagnostics.shortFrames == 4 && receiver.processed == 1);
    for (unsigned size : {257, 300, 512, 1024}) {
        push(stream, std::vector<uint8_t>(size, 9)); receiver.task();
        assert(stream.available() == 0);
    }
    assert(receiver.diagnostics.oversizedFrames == 4);
    push(stream, frame(2, 256)); receiver.task();
    assert(receiver.processed == 2);
    push(stream, frame(9)); receiver.task();
    assert(receiver.diagnostics.foreignFrames == 1 && receiver.processed == 2);
    push(stream, frame(0)); receiver.task();
    assert(receiver.processed == 3 && receiver.replies == 2); // no broadcast reply
    for (unsigned i = 0; i < 500; ++i) {
        auto damaged = frame(); damaged.back() ^= 1;
        push(stream, damaged); receiver.task();
        push(stream, frame()); receiver.task();
    }
    assert(receiver.diagnostics.crcErrors == 500 && receiver.processed == 503);
    stream.failAfter = 3;
    push(stream, frame()); receiver.task();
    assert(receiver.diagnostics.readErrors == 1);
    stream.buffer.clear(); stream.failAfter = -1;
    push(stream, frame()); receiver.task();
    assert(receiver.processed == 504);
    assert(receiver.diagnostics.calls == receiver.diagnostics.completed);
    std::cout << "PASS: short frames, 256/257/300/512/1024-byte backlogs, foreign addresses, broadcasts, CRC faults, read failures, recovery and heartbeat\n";
}
