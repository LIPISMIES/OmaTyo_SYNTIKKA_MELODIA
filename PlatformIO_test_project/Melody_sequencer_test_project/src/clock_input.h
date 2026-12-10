#pragma once

#include <stdint.h>

void clockInputBegin();
uint16_t clockInputUpdate(uint16_t tempoReading);
bool clockInputIsExternal();
uint16_t clockInputInternalBpm(uint16_t tempoReading);
