#include "gate_output.h"

#include <Arduino.h>

#include "board_pins.h"

namespace {

constexpr uint16_t GATE_PULSE_WIDTH_TIMER_TICKS = 2000;

} // namespace

ISR(TIMER1_COMPA_vect) {
	digitalWrite(BoardPins::GATE_OUT, LOW);
	TIMSK1 &= ~(1 << OCIE1A);
}

void gateOutputBegin() {
	pinMode(BoardPins::GATE_OUT, OUTPUT);
	digitalWrite(BoardPins::GATE_OUT, LOW);

	noInterrupts();
	TCCR1A = 0;
	TCCR1B = 0;
	TCNT1 = 0;
	TIMSK1 &= ~(1 << OCIE1A);
	TCCR1B |= (1 << CS11);
	interrupts();
}

void gateOutputTrigger(unsigned long now) {
	(void)now;
	noInterrupts();
	digitalWrite(BoardPins::GATE_OUT, HIGH);
	TCNT1 = 0;
	OCR1A = GATE_PULSE_WIDTH_TIMER_TICKS;
	TIFR1 = (1 << OCF1A);
	TIMSK1 |= (1 << OCIE1A);
	interrupts();
}

void gateOutputUpdate(unsigned long now) {
	(void)now;
}
