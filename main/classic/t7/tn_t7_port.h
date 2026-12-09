#ifndef TN_T7_PORT_H
#define TN_T7_PORT_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#define TN_T7_EE_BYTES 4098u
void tn_t7_bind(const uint8_t *rom,size_t size);
void tn_t7_ee_export(uint8_t out[TN_T7_EE_BYTES]);
void tn_t7_ee_import(const uint8_t in[TN_T7_EE_BYTES]);
#endif
