/* TamaNest motion sensor (QMI8658): on only while a classic toy wants shakes (motion.c). */
#pragma once
#include <stdbool.h>
#include <stdint.h>

bool motion_on(void);     /* switch the accelerometer on (false: no sensor) */
void motion_off(void);    /* back to powered down */
bool motion_jolt(int gap_ms);       /* read one sample (call every ~8-10 ms): true = a shake / tap (max one per gap_ms) */
bool motion_sample(int16_t a[3]);   /* read one raw sample (+/-4 g, 8192 per g); false = not on / read error */
void motion_keys(void);   /* a button changed: ignore the sensor for a moment (pressing jolts the board) */
