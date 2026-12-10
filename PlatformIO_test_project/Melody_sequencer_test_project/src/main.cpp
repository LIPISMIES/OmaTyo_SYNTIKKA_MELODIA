#include <Arduino.h>

#include "clock_input.h"
#include "gate_output.h"
#include "mcp4821.h"
#include "potentiometer.h"
#include "rotary_encoder.h"
#include "sequence.h"

void setup() {
#if ENABLE_SEQUENCE_SERIAL
	Serial.begin(57600);
#endif

	mcp4821Begin();
	potentiometerBegin();
	clockInputBegin();
	gateOutputBegin();
	sequenceBegin();
	rotaryEncoderBegin();

#if ENABLE_SEQUENCE_SERIAL
	Serial.println(F("Ready. Press start/stop to run or stop the sequence."));
#endif
}

void loop() {
	const unsigned long now = millis();
	const uint16_t tempoReading = potentiometerUpdate();
	const uint16_t externalTickCount = clockInputUpdate(tempoReading);

	sequenceSetTempoBpm(clockInputInternalBpm(tempoReading));
	sequenceUpdate(now, clockInputIsExternal(), externalTickCount);
	gateOutputUpdate(now);
	sequenceApplyEncoderDelta(rotaryEncoderUpdate());
	if (rotaryEncoderButtonPressed()) {
		sequenceSaveSettings();
	}
	sequenceSettingsUpdate();
}
