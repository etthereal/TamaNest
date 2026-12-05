#pragma once
/* Meets / On: the toy's Bluetooth (MyMeets / MixingMeets apps) over the ESP32-S3's BLE. Design after Rurounik's tg18_ble
 * (TamaNest contribution 2026-12-03): a NimBLE peripheral "TMGC_meets", service 0xFFF0, 0xFFF1 notify (game -> phone),
 * 0xFFF2 write (phone -> game). The game itself checks and stores everything (the emulated radio module of the T18 core);
 * nothing is faked here. Bluetooth is only on while the game wants to be found (its app mode). */
#include <stdbool.h>
#include <stdint.h>

/* the emulator task, between steps: starts / stops Bluetooth as the game asks, moves data both ways */
void t18ble_service(void);
/* the game ended: Bluetooth off at once */
void t18ble_stop_now(void);
bool t18ble_on(void);
/* the game ended (after t18ble_stop_now): free the message queues */
void t18ble_release(void);
/* statistics for the log (packets to the game / to the phone, connected) */
void t18ble_stats(uint32_t *rx, uint32_t *tx, int *connected, int *subscribed);
/* (main.c) the session recorder: 0 / 1 phone disconnected / connected, 2 a message the game took */
void t18rec_ble(int type, const uint8_t *d, int n);
