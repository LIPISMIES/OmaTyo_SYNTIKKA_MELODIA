#include "sequence.h"

#include <Arduino.h>
#include <EEPROM.h>
#include <avr/eeprom.h>

#include "board_pins.h"
#include "gate_output.h"
#include "mcp4821.h"

namespace {

constexpr uint8_t STEP_COUNT = 8;
constexpr unsigned long DEBOUNCE_MS = 20;
constexpr unsigned long BUTTON_SCAN_INTERVAL_MS = 5;
constexpr unsigned int CHANNEL_SETTLE_US = 10;
constexpr int EEPROM_SETTINGS_ADDRESS = 0;
constexpr uint8_t EEPROM_SETTINGS_MAGIC = 0x4D;
constexpr uint8_t EEPROM_SETTINGS_VERSION = 1;
constexpr uint8_t EEPROM_SETTINGS_HEADER_SIZE = 2;
constexpr uint8_t EEPROM_SETTINGS_CHECKSUM_ADDRESS =
		EEPROM_SETTINGS_ADDRESS + EEPROM_SETTINGS_HEADER_SIZE + STEP_COUNT;
constexpr uint8_t EEPROM_WRITE_COUNT = STEP_COUNT + 4;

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
		{BoardPins::STEP_IN, HIGH, HIGH, 0},
		{BoardPins::STEP_IN, HIGH, HIGH, 0},
		{BoardPins::STEP_IN, HIGH, HIGH, 0},
		{BoardPins::STEP_IN, HIGH, HIGH, 0},
		{BoardPins::STEP_IN, HIGH, HIGH, 0},
};

bool running = false;
uint8_t currentStep = 0;
uint8_t selectedStep = 0;
int8_t voltageTicks[STEP_COUNT] = {12, 12, 12, 12, 12, 12, 12, 12};
uint16_t tempoBpm = 120;
unsigned long lastStepMs = 0;
unsigned long lastButtonScanMs = 0;
bool previousExternalClock = false;
uint8_t pendingEepromAddresses[EEPROM_WRITE_COUNT];
uint8_t pendingEepromValues[EEPROM_WRITE_COUNT];
uint8_t pendingEepromWriteIndex = 0;
bool eepromWritePending = false;

uint8_t settingsChecksum(const uint8_t values[STEP_COUNT]) {
	uint8_t checksum = 0xA7;
	for (uint8_t step = 0; step < STEP_COUNT; ++step) {
		checksum = static_cast<uint8_t>((checksum << 1) | (checksum >> 7));
		checksum ^= values[step];
	}
	return checksum;
}

void loadVoltageSettings() {
	if (EEPROM.read(EEPROM_SETTINGS_ADDRESS) != EEPROM_SETTINGS_MAGIC
			|| EEPROM.read(EEPROM_SETTINGS_ADDRESS + 1)
					!= EEPROM_SETTINGS_VERSION) {
		return;
	}

	uint8_t values[STEP_COUNT];
	for (uint8_t step = 0; step < STEP_COUNT; ++step) {
		values[step] = EEPROM.read(
				EEPROM_SETTINGS_ADDRESS + EEPROM_SETTINGS_HEADER_SIZE + step);
		if (values[step] > 24) {
			return;
		}
	}

	if (EEPROM.read(EEPROM_SETTINGS_CHECKSUM_ADDRESS)
			!= settingsChecksum(values)) {
		return;
	}

	for (uint8_t step = 0; step < STEP_COUNT; ++step) {
		voltageTicks[step] = static_cast<int8_t>(values[step]);
	}
}

void queueVoltageSettingsSave() {
	uint8_t values[STEP_COUNT];
	for (uint8_t step = 0; step < STEP_COUNT; ++step) {
		values[step] = static_cast<uint8_t>(voltageTicks[step]);
	}
	const uint8_t checksum = settingsChecksum(values);

	bool settingsMatch = EEPROM.read(EEPROM_SETTINGS_ADDRESS)
			== EEPROM_SETTINGS_MAGIC
			&& EEPROM.read(EEPROM_SETTINGS_ADDRESS + 1)
					== EEPROM_SETTINGS_VERSION
			&& EEPROM.read(EEPROM_SETTINGS_CHECKSUM_ADDRESS) == checksum;
	for (uint8_t step = 0; step < STEP_COUNT && settingsMatch; ++step) {
		settingsMatch = EEPROM.read(
				EEPROM_SETTINGS_ADDRESS + EEPROM_SETTINGS_HEADER_SIZE + step)
				== values[step];
	}
	if (settingsMatch) {
		return;
	}

	pendingEepromAddresses[0] = EEPROM_SETTINGS_ADDRESS;
	pendingEepromValues[0] = 0;
	pendingEepromAddresses[1] = EEPROM_SETTINGS_ADDRESS + 1;
	pendingEepromValues[1] = EEPROM_SETTINGS_VERSION;
	for (uint8_t step = 0; step < STEP_COUNT; ++step) {
		pendingEepromAddresses[2 + step] =
				EEPROM_SETTINGS_ADDRESS + EEPROM_SETTINGS_HEADER_SIZE + step;
		pendingEepromValues[2 + step] = values[step];
	}
	pendingEepromAddresses[2 + STEP_COUNT] =
			EEPROM_SETTINGS_CHECKSUM_ADDRESS;
	pendingEepromValues[2 + STEP_COUNT] = checksum;
	pendingEepromAddresses[3 + STEP_COUNT] = EEPROM_SETTINGS_ADDRESS;
	pendingEepromValues[3 + STEP_COUNT] = EEPROM_SETTINGS_MAGIC;
	pendingEepromWriteIndex = 0;
	eepromWritePending = true;
}

void updatePendingSettingsSave() {
	if (!eepromWritePending || !eeprom_is_ready()) {
		return;
	}

	while (pendingEepromWriteIndex < EEPROM_WRITE_COUNT) {
		const uint8_t address =
				pendingEepromAddresses[pendingEepromWriteIndex];
		const uint8_t value = pendingEepromValues[pendingEepromWriteIndex];
		if (EEPROM.read(address) != value) {
			EEPROM.update(address, value);
			++pendingEepromWriteIndex;
			return;
		}
		++pendingEepromWriteIndex;
	}

	eepromWritePending = false;
}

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
#if ENABLE_SEQUENCE_SERIAL
	Serial.print(F("[DAC] Step "));
	Serial.print(step + 1);
	Serial.print(F(": target "));
	Serial.print(static_cast<float>(milliVolts) / 1000.0f, 3);
	Serial.print(F(" V, code "));
	Serial.print(result.dacCode);
	Serial.print(F(", command 0x"));
	Serial.println(result.commandWord, HEX);
#else
	(void)result;
#endif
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
#if ENABLE_SEQUENCE_SERIAL
			Serial.print(F("Step "));
			Serial.print(step + 1);
			Serial.print(F(" pressed (LED channel Y"));
			Serial.print(step);
			Serial.println(F(")"));
			Serial.print(F("Step "));
			Serial.print(step + 1);
			Serial.println(F(" selected for voltage editing"));
#endif
		}
	}

	selectLedChannel(currentStep);
}

} // namespace

void sequenceBegin() {
	loadVoltageSettings();
	pinMode(BoardPins::DEMUX_A, OUTPUT);
	pinMode(BoardPins::DEMUX_B, OUTPUT);
	pinMode(BoardPins::DEMUX_C, OUTPUT);
	pinMode(BoardPins::ENCODER_SWITCH, INPUT_PULLUP);
	pinMode(BoardPins::START_STOP, INPUT_PULLUP);
	pinMode(BoardPins::STEP_IN, INPUT_PULLUP);
	selectLedChannel(currentStep);
	outputStepVoltage(currentStep);
}

void sequenceUpdate(unsigned long now, bool externalClock, uint16_t externalTickCount) {
	bool startedThisUpdate = false;
	if (pressedEvent(startButton, now)) {
		running = !running;
		if (running) {
			startedThisUpdate = true;
			lastStepMs = now;
			selectLedChannel(currentStep);
			outputStepVoltage(currentStep);
			gateOutputTrigger(now);
#if ENABLE_SEQUENCE_SERIAL
			Serial.println("Sequence started");
#endif
		} else {
#if ENABLE_SEQUENCE_SERIAL
			Serial.println("Sequence stopped");
#endif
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
			? externalTickCount > 0
			: now - lastStepMs >= stepIntervalMs;
	if (running && !startedThisUpdate && stepDue) {
		const uint16_t stepsToAdvance =
				externalClock ? externalTickCount : 1;
		currentStep = (currentStep + stepsToAdvance % STEP_COUNT) % STEP_COUNT;
		selectLedChannel(currentStep);
		outputStepVoltage(currentStep);
		gateOutputTrigger(now);
		if (!externalClock) {
			lastStepMs += stepIntervalMs;
		}
	}
}

void sequenceSaveSettings() {
	queueVoltageSettingsSave();
#if ENABLE_SEQUENCE_SERIAL
	Serial.println(F("[EEPROM] Step voltage save queued"));
#endif
}

void sequenceSettingsUpdate() {
	updatePendingSettingsSave();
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
#if ENABLE_SEQUENCE_SERIAL
	Serial.print(F("[EDIT] Step "));
	Serial.print(selectedStep + 1);
	Serial.print(F(" set to "));
	Serial.print(
			static_cast<float>(stepVoltageMilliVolts(selectedStep)) / 1000.0f, 3);
	Serial.println(F(" V"));
#endif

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
