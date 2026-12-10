#include "clock_input.h"

#include <Arduino.h>

#include "board_pins.h"

namespace {

constexpr uint16_t ADC_MAX = 1023;
constexpr uint32_t MIN_CLOCK_TIMEOUT_US = 500000UL;
constexpr uint32_t MAX_CLOCK_INTERVAL_US = 10000000UL;
constexpr uint32_t MIN_PULSE_INTERVAL_US = 20;
constexpr uint8_t PULSE_QUEUE_SIZE = 64;

volatile uint32_t pulseQueue[PULSE_QUEUE_SIZE];
volatile uint8_t pulseWriteIndex = 0;
volatile uint8_t pulseReadIndex = 0;
volatile uint32_t lastPulseMicros = 0;
volatile bool havePulse = false;
volatile bool pulseQueueOverflow = false;

uint32_t previousPulseMicros = 0;
uint32_t measuredIntervalUs = 0;
uint8_t divisionPhase = 0;
uint8_t pendingSubsteps = 0;
uint32_t nextSubstepMicros = 0;
uint32_t substepIntervalUs = 0;
int8_t previousRatio = 0;
bool havePulseCandidate = false;
bool externalClockActive = false;

void receiveClockPulse() {
	const uint32_t pulseMicros = micros();
	if (havePulse && pulseMicros - lastPulseMicros < MIN_PULSE_INTERVAL_US) {
		return;
	}

	const uint8_t nextWriteIndex =
			(pulseWriteIndex + 1) % PULSE_QUEUE_SIZE;
	if (nextWriteIndex == pulseReadIndex) {
		pulseQueueOverflow = true;
		return;
	}

	pulseQueue[pulseWriteIndex] = pulseMicros;
	pulseWriteIndex = nextWriteIndex;
	lastPulseMicros = pulseMicros;
	havePulse = true;
}

int8_t ratioFromReading(uint16_t reading) {
	const uint32_t ratioIndex =
			(static_cast<uint32_t>(reading) * 8 + ADC_MAX / 2) / ADC_MAX;
	return static_cast<int8_t>(ratioIndex) - 4;
}

uint32_t clockTimeoutUs() {
	const uint32_t timeout = measuredIntervalUs * 3;
	return timeout > MIN_CLOCK_TIMEOUT_US
			? timeout
			: MIN_CLOCK_TIMEOUT_US;
}

void resetClockTracking() {
	previousPulseMicros = 0;
	measuredIntervalUs = 0;
	divisionPhase = 0;
	pendingSubsteps = 0;
	nextSubstepMicros = 0;
	substepIntervalUs = 0;
	havePulseCandidate = false;
	externalClockActive = false;
}

void addDueSubsteps(uint32_t throughMicros, uint16_t &tickCount) {
	while (pendingSubsteps > 0
			&& static_cast<int32_t>(throughMicros - nextSubstepMicros) >= 0) {
		++tickCount;
		--pendingSubsteps;
		nextSubstepMicros += substepIntervalUs;
	}
}

void scheduleSubsteps(uint32_t pulseMicros, int8_t ratio) {
	const uint8_t multiplier = 1U << ratio;
	pendingSubsteps = multiplier - 1;
	substepIntervalUs = measuredIntervalUs / multiplier;
	if (substepIntervalUs == 0) {
		substepIntervalUs = 1;
	}
	nextSubstepMicros = pulseMicros + substepIntervalUs;
}

} // namespace

void clockInputBegin() {
	pinMode(BoardPins::CLOCK_IN, INPUT_PULLUP);
	attachInterrupt(
			digitalPinToInterrupt(BoardPins::CLOCK_IN), receiveClockPulse, RISING);
}

uint16_t clockInputUpdate(uint16_t tempoReading) {
	noInterrupts();
	const bool queueOverflow = pulseQueueOverflow;
	if (queueOverflow) {
		pulseReadIndex = pulseWriteIndex;
		pulseQueueOverflow = false;
	}
	interrupts();

	if (queueOverflow) {
		resetClockTracking();
		return 0;
	}

	const int8_t ratio = ratioFromReading(ADC_MAX - tempoReading);
	uint16_t tickCount = 0;
	if (ratio != previousRatio) {
		divisionPhase = 0;
		pendingSubsteps = 0;
		previousRatio = ratio;
	}

	for (uint8_t processed = 0; processed < PULSE_QUEUE_SIZE; ++processed) {
		uint32_t pulseMicros;
		noInterrupts();
		if (pulseReadIndex == pulseWriteIndex) {
			interrupts();
			break;
		}
		pulseMicros = pulseQueue[pulseReadIndex];
		pulseReadIndex = (pulseReadIndex + 1) % PULSE_QUEUE_SIZE;
		interrupts();

		if (havePulseCandidate) {
			const uint32_t intervalUs = pulseMicros - previousPulseMicros;
			const uint32_t maximumGapUs = externalClockActive
					? clockTimeoutUs()
					: MAX_CLOCK_INTERVAL_US;
			if (intervalUs > maximumGapUs) {
				resetClockTracking();
			}
		}

		if (!havePulseCandidate) {
			previousPulseMicros = pulseMicros;
			havePulseCandidate = true;
			continue;
		}

		const uint32_t intervalUs = pulseMicros - previousPulseMicros;
		if (externalClockActive) {
			addDueSubsteps(pulseMicros, tickCount);
			pendingSubsteps = 0;
		}
		previousPulseMicros = pulseMicros;
		measuredIntervalUs = intervalUs;

		if (!externalClockActive) {
			externalClockActive = true;
			divisionPhase = 0;
			++tickCount;
		} else if (ratio < 0) {
			const uint8_t division = 1U << -ratio;
			divisionPhase = (divisionPhase + 1) % division;
			if (divisionPhase == 0) {
				++tickCount;
			}
		} else {
			++tickCount;
		}

		if (ratio > 0) {
			scheduleSubsteps(pulseMicros, ratio);
		}
	}

	uint32_t latestPulseMicros;
	bool hasReceivedPulse;
	noInterrupts();
	latestPulseMicros = lastPulseMicros;
	hasReceivedPulse = havePulse;
	interrupts();

	const uint32_t currentMicros = micros();
	if (!hasReceivedPulse
			|| !externalClockActive
			|| currentMicros - latestPulseMicros > clockTimeoutUs()) {
		if (externalClockActive
				&& currentMicros - latestPulseMicros > clockTimeoutUs()) {
			resetClockTracking();
		}
		externalClockActive = false;
		return tickCount;
	}

	addDueSubsteps(currentMicros, tickCount);
	return tickCount;
}

bool clockInputIsExternal() {
	return externalClockActive;
}

uint16_t clockInputInternalBpm(uint16_t tempoReading) {
	const uint32_t bpm =
			50 + (static_cast<uint32_t>(ADC_MAX - tempoReading) * 450 + ADC_MAX / 2)
					/ ADC_MAX;
	return static_cast<uint16_t>(bpm);
}
