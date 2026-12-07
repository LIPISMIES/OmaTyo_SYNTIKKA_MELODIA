#include "sequence.h"

#include <Arduino.h>
#include "board_pins.h"

#if 0 // Button-driven sequence, temporarily disabled for hardware testing.
#include "gate_output.h"
#include "mcp4821.h"

namespace {

constexpr uint8_t STEP_COUNT = 3;
constexpr unsigned long DEBOUNCE_MS = 35;
constexpr unsigned long BUTTON_SCAN_INTERVAL_MS = 10;
constexpr unsigned int CHANNEL_SETTLE_US = 100;

struct ButtonState {
	uint8_t pin;
	bool stableState;
	bool lastReading;
	unsigned long lastChangeMs;
};

ButtonState startButton{BoardPins::START_STOP, HIGH, HIGH, 0};
ButtonState stepButtons[STEP_COUNT] = {
		{BoardPins::STEP_IN, HIGH, HIGH, 0},
		{BoardPins::STEP_IN, HIGH, HIGH, 0},
		{BoardPins::STEP_IN, HIGH, HIGH, 0},
};

bool running = false;
uint8_t currentStep = 0;
uint8_t selectedStep = 0;
int8_t voltageTicks[STEP_COUNT] = {12, 12, 12};
uint16_t tempoBpm = 120;
unsigned long lastStepMs = 0;
unsigned long lastButtonScanMs = 0;
bool previousExternalClock = false;

bool pressedEvent(ButtonState &button, unsigned long now) {
	const bool reading = digitalRead(button.pin);

	if (reading != button.lastReading) {
		button.lastReading = reading;
		button.lastChangeMs = now;
	}

	if (reading != button.stableState && now - button.lastChangeMs >= DEBOUNCE_MS) {
		button.stableState = reading;
		return reading == LOW;
	}

	return false;
}

void selectLedChannel(uint8_t channel) {
	digitalWrite(BoardPins::DEMUX_A, channel & 0x01);
	digitalWrite(BoardPins::DEMUX_B, (channel >> 1) & 0x01);
	digitalWrite(BoardPins::DEMUX_C, (channel >> 2) & 0x01);
}

uint16_t stepVoltageMilliVolts(uint8_t step) {
	return 1000 + (static_cast<uint16_t>(voltageTicks[step]) * 1000 + 6) / 12;
}

void outputStepVoltage(uint8_t step) {
	const uint16_t milliVolts = stepVoltageMilliVolts(step);
	const Mcp4821WriteResult result = mcp4821WriteVoltageMilliVolts(milliVolts);
	Serial.print(F("[DAC] Step "));
	Serial.print(step + 1);
	Serial.print(F(": target "));
	Serial.print(static_cast<float>(milliVolts) / 1000.0f, 3);
	Serial.print(F(" V, code "));
	Serial.print(result.dacCode);
	Serial.print(F(", command 0x"));
	Serial.println(result.commandWord, HEX);
}

void scanStepButtons(unsigned long now) {
	for (uint8_t step = 0; step < STEP_COUNT; ++step) {
		selectLedChannel(step);
		delayMicroseconds(CHANNEL_SETTLE_US);

		if (pressedEvent(stepButtons[step], now)) {
			selectedStep = step;
			if (!running) {
				currentStep = step;
				outputStepVoltage(currentStep);
			}
			Serial.print(F("Step "));
			Serial.print(step + 1);
			Serial.print(F(" pressed (LED channel Y"));
			Serial.print(step);
			Serial.println(F(")"));
			Serial.print(F("Step "));
			Serial.print(step + 1);
			Serial.println(F(" selected for voltage editing"));
		}
	}

	selectLedChannel(currentStep);
}

} // namespace

void sequenceBegin() {
	pinMode(BoardPins::DEMUX_A, OUTPUT);
	pinMode(BoardPins::DEMUX_B, OUTPUT);
	pinMode(BoardPins::DEMUX_C, OUTPUT);
	pinMode(BoardPins::ENCODER_SWITCH, INPUT_PULLUP);
	pinMode(BoardPins::START_STOP, INPUT_PULLUP);
	pinMode(BoardPins::STEP_IN, INPUT_PULLUP);
	selectLedChannel(currentStep);
	outputStepVoltage(currentStep);
}

void sequenceUpdate(unsigned long now, bool externalClock, bool externalTick) {
	bool startedThisUpdate = false;
	if (pressedEvent(startButton, now)) {
		running = !running;
		if (running) {
			startedThisUpdate = true;
			lastStepMs = now;
			selectLedChannel(currentStep);
			outputStepVoltage(currentStep);
			gateOutputTrigger(now);
			Serial.println("Sequence started");
		} else {
			Serial.println("Sequence stopped");
		}
	}

	if (now - lastButtonScanMs >= BUTTON_SCAN_INTERVAL_MS) {
		lastButtonScanMs = now;
		scanStepButtons(now);
	}

	if (externalClock != previousExternalClock) {
		lastStepMs = now;
		previousExternalClock = externalClock;
	}

	const unsigned long stepIntervalMs = 60000UL / tempoBpm;
	const bool stepDue = externalClock
			? externalTick
			: now - lastStepMs >= stepIntervalMs;
	if (running && !startedThisUpdate && stepDue) {
		currentStep = (currentStep + 1) % STEP_COUNT;
		selectLedChannel(currentStep);
		outputStepVoltage(currentStep);
		gateOutputTrigger(now);
		if (!externalClock) {
			lastStepMs = now;
		}
	}
}

void sequenceApplyEncoderDelta(int8_t delta) {
	if (delta == 0) {
		return;
	}

	const int16_t newTicks = voltageTicks[selectedStep] + delta;
	if (newTicks < 0 || newTicks > 24) {
		return;
	}

	voltageTicks[selectedStep] = static_cast<int8_t>(newTicks);
	Serial.print(F("[EDIT] Step "));
	Serial.print(selectedStep + 1);
	Serial.print(F(" set to "));
	Serial.print(
			static_cast<float>(stepVoltageMilliVolts(selectedStep)) / 1000.0f, 3);
	Serial.println(F(" V"));

	if (!running || selectedStep == currentStep) {
		outputStepVoltage(selectedStep);
	}
}

void sequenceSetTempoBpm(uint16_t bpm) {
	if (bpm < 50) {
		tempoBpm = 50;
	} else if (bpm > 500) {
		tempoBpm = 500;
	} else {
		tempoBpm = bpm;
	}
}
#endif

#include "mcp4821.h"

namespace {

constexpr uint8_t HW_TEST_LEVEL_COUNT = 25;
constexpr unsigned long HW_TEST_INTERVAL_MS = 1000;
constexpr unsigned long BUTTON_DEBOUNCE_MS = 35;
constexpr unsigned long BUTTON_SCAN_INTERVAL_MS = 10;
constexpr unsigned int CHANNEL_SETTLE_US = 100;

struct ButtonState {
	bool stableState;
	bool lastReading;
	unsigned long lastChangeMs;
};

uint8_t hwTestLevel = 0;
unsigned long lastHwTestLevelMs = 0;
unsigned long lastButtonScanMs = 0;
ButtonState startButton{HIGH, HIGH, 0};
ButtonState encoderButton{HIGH, HIGH, 0};
ButtonState stepButtons[3] = {
		{HIGH, HIGH, 0},
		{HIGH, HIGH, 0},
		{HIGH, HIGH, 0},
};

bool pressedEvent(ButtonState &button, uint8_t pin, unsigned long now) {
	const bool reading = digitalRead(pin);
	if (reading != button.lastReading) {
		button.lastReading = reading;
		button.lastChangeMs = now;
	}

	if (reading != button.stableState
			&& now - button.lastChangeMs >= BUTTON_DEBOUNCE_MS) {
		button.stableState = reading;
		return reading == LOW;
	}

	return false;
}

void selectButtonChannel(uint8_t channel) {
	digitalWrite(BoardPins::DEMUX_A, channel & 0x01);
	digitalWrite(BoardPins::DEMUX_B, (channel >> 1) & 0x01);
	digitalWrite(BoardPins::DEMUX_C, (channel >> 2) & 0x01);
}

// HW Test: Button Press
void scanButtons(unsigned long now) {
	if (pressedEvent(startButton, BoardPins::START_STOP, now)) {
		Serial.println(F("Button press detected"));
	}
	if (pressedEvent(encoderButton, BoardPins::ENCODER_SWITCH, now)) {
		Serial.println(F("Button press detected"));
	}

	for (uint8_t channel = 0; channel < 3; ++channel) {
		selectButtonChannel(channel);
		delayMicroseconds(CHANNEL_SETTLE_US);
		if (pressedEvent(stepButtons[channel], BoardPins::STEP_IN, now)) {
			Serial.println(F("Button press detected"));
		}
	}

	selectButtonChannel(0);
}

void outputHwTestLevel() {
	const uint16_t milliVolts =
			1000 + (static_cast<uint16_t>(hwTestLevel) * 1000 + 6) / 12;
	mcp4821WriteVoltageMilliVolts(milliVolts);
}

} // namespace

// HW Test Sequence: step through every supported sequencer voltage once per second.
void sequenceBegin() {
	pinMode(BoardPins::DEMUX_A, OUTPUT);
	pinMode(BoardPins::DEMUX_B, OUTPUT);
	pinMode(BoardPins::DEMUX_C, OUTPUT);
	pinMode(BoardPins::START_STOP, INPUT_PULLUP);
	pinMode(BoardPins::STEP_IN, INPUT_PULLUP);
	pinMode(BoardPins::ENCODER_SWITCH, INPUT_PULLUP);
	hwTestLevel = 0;
	lastHwTestLevelMs = millis();
	lastButtonScanMs = lastHwTestLevelMs;
	outputHwTestLevel();
}

void sequenceUpdate(unsigned long now, bool, bool) {
	if (now - lastButtonScanMs >= BUTTON_SCAN_INTERVAL_MS) {
		lastButtonScanMs = now;
		scanButtons(now);
	}

	if (now - lastHwTestLevelMs >= HW_TEST_INTERVAL_MS) {
		lastHwTestLevelMs = now;
		hwTestLevel = (hwTestLevel + 1) % HW_TEST_LEVEL_COUNT;
		outputHwTestLevel();
	}
}

void sequenceApplyEncoderDelta(int8_t) {}

void sequenceSetTempoBpm(uint16_t) {}
