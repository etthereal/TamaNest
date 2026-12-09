#ifndef TN_MINI191X_H
#define TN_MINI191X_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
/* GPL191X, 1.5 MHz oscillator. Tick = 1/1024 oscillator cycle. */
bool dt_init(const uint8_t *rom,size_t size);
void dt_display(uint8_t pixels[960]);
bool dt_lcd_on(void);
uint8_t dt_wave_state(void);
uint8_t dt_wave_elapsed(void);
uint8_t dt_wave_result(void);
bool dt_wave_pin_enabled(void);
uint16_t dt_step_timer(void);
bool dt_step_input_ready(void);
bool mini_init(const uint8_t *rom,size_t size);
bool mini_run(uint32_t ticks);
void mini_keys(uint8_t mask);
void mini_display(uint8_t pixels[256]);
uint32_t mini_tone(void);
uint32_t mini_state_size(void);
void mini_save(uint8_t *out);
bool mini_load(const uint8_t *in,uint32_t n);
uint16_t mini_pc(void);
uint8_t mini_fault_opcode(void);
#endif
