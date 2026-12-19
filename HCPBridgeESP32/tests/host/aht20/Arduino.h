#pragma once
#include <cstdint>
#include <cstddef>
extern uint32_t mockTime;
inline uint32_t millis(){return mockTime;}
inline void delay(uint32_t ms){mockTime+=ms;}
