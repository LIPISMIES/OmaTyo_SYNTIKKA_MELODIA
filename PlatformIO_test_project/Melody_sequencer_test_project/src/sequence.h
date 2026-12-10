#pragma once

#include <stdint.h>

void sequenceBegin();
void sequenceUpdate(unsigned long now, bool externalClock, uint16_t externalTickCount);
void sequenceSaveSettings();
void sequenceSettingsUpdate();
void sequenceApplyEncoderDelta(int8_t delta);
void sequenceSetTempoBpm(uint16_t bpm);
