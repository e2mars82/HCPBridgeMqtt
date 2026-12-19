#pragma once
#include <Arduino.h>
#include <Wire.h>

// AHT20 at 0x38, including the 0x1B/0x1C/0x1E initialization used by
// newer Aosong revisions. Read status directly, as supported by AHT20 modules
// that do not acknowledge the optional 0x71 command.
class Aht20Sensor {
public:
    const char *errorText() const { return error; }

    bool begin(TwoWire &wire) {
        bus = &wire;
        error = "";
        delay(100);
        bus->beginTransmission(address);
        if (bus->endTransmission() != 0) return fail("no I2C acknowledgement at 0x38");
        const uint8_t reset = 0xBA;
        if (!command(&reset, 1)) return false;
        delay(20);
        uint8_t status;
        if (!waitReady(status)) return false;
        if ((status & 0x18) != 0x18) {
            const uint8_t initialize[] = {0xBE, 0x08, 0x00};
            // Some calibrated modules NACK this legacy initialization command.
            command(initialize, sizeof(initialize));
            delay(10);
            if (!waitReady(status)) return false;
            if ((status & 0x18) != 0x18) {
                for (uint8_t reg : {uint8_t(0x1B), uint8_t(0x1C), uint8_t(0x1E)}) {
                    if (!initializeRegister(reg)) break;
                }
                delay(10);
                if (!waitReady(status)) return false;
            }
        }
        // Older revisions expose only the calibrated bit, newer ones also bit 4.
        if (!(status & 0x08)) return fail("calibration not ready");
        error = "";
        return true;
    }

    bool read(float &temperature, float &humidity) {
        error = "";
        if (!bus) return fail("I2C not initialized");
        const uint8_t measure[] = {0xAC, 0x33, 0x00};
        if (!command(measure, sizeof(measure))) return false;
        delay(80);
        uint8_t status;
        if (!waitReady(status)) return false;
        if (!(status & 0x08)) return fail("calibration lost");
        uint8_t data[7];
        if (!receive(data, sizeof(data))) return false;
        if (data[0] & 0x80) return fail("measurement still busy");
        if (!(data[0] & 0x08)) return fail("measurement not calibrated");
        if (crc8(data, 6) != data[6]) return fail("CRC mismatch");

        const uint32_t rawHumidity = (uint32_t(data[1]) << 12) |
            (uint32_t(data[2]) << 4) | (data[3] >> 4);
        const uint32_t rawTemperature = (uint32_t(data[3] & 0x0F) << 16) |
            (uint32_t(data[4]) << 8) | data[5];
        humidity = rawHumidity * (100.0f / 1048576.0f);
        temperature = rawTemperature * (200.0f / 1048576.0f) - 50.0f;
        return true;
    }

private:
    static constexpr uint8_t address = 0x38;
    TwoWire *bus = nullptr;
    const char *error = "";

    bool fail(const char *message) { error = message; return false; }
    bool command(const uint8_t *data, size_t count) {
        bus->beginTransmission(address);
        if (bus->write(data, count) != count) {
            bus->endTransmission();
            return fail("I2C write incomplete");
        }
        if (bus->endTransmission() != 0) return fail("I2C command not acknowledged");
        return true;
    }
    bool receive(uint8_t *data, size_t count) {
        if (bus->requestFrom(address, uint8_t(count)) != count) return fail("I2C response incomplete");
        for (size_t index = 0; index < count; ++index) {
            const int value = bus->read();
            if (value < 0) return fail("I2C read failed");
            data[index] = uint8_t(value);
        }
        return true;
    }
    bool waitReady(uint8_t &status) {
        const uint32_t started = millis();
        do {
            if (!receive(&status, 1)) return false;
            if (!(status & 0x80)) return true;
            delay(5);
        } while (uint32_t(millis() - started) < 250);
        return fail("busy timeout");
    }
    bool initializeRegister(uint8_t reg) {
        const uint8_t select[] = {reg, 0x00, 0x00};
        if (!command(select, sizeof(select))) return false;
        delay(5);
        uint8_t values[3];
        if (!receive(values, sizeof(values))) return false;
        delay(10);
        const uint8_t restore[] = {uint8_t(0xB0 | reg), values[1], values[2]};
        if (!command(restore, sizeof(restore))) return false;
        delay(5);
        return true;
    }
    static uint8_t crc8(const uint8_t *data, size_t count) {
        uint8_t crc = 0xFF;
        for (size_t index = 0; index < count; ++index) {
            crc ^= data[index];
            for (unsigned bit = 0; bit < 8; ++bit)
                crc = crc & 0x80 ? uint8_t((crc << 1) ^ 0x31) : uint8_t(crc << 1);
        }
        return crc;
    }
};
