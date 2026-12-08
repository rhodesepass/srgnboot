#pragma once

#include <stdint.h>

#define TOUCH_RESET_PIN 6u

void delay_us(uint32_t us);
void bridge_receive(void);
