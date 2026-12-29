#ifndef SERIAL_STUB_TUSB_H
#define SERIAL_STUB_TUSB_H
#include <stdbool.h>
#include <stdint.h>

bool     tud_cdc_n_ready(uint8_t itf);
bool     tud_cdc_n_connected(uint8_t itf);
uint32_t tud_cdc_n_available(uint8_t itf);
uint32_t tud_cdc_n_read(uint8_t itf, void *buf, uint32_t bufsize);
uint32_t tud_cdc_n_write_available(uint8_t itf);
uint32_t tud_cdc_n_write(uint8_t itf, const void *buf, uint32_t bufsize);
uint32_t tud_cdc_n_write_char(uint8_t itf, char ch);
uint32_t tud_cdc_n_write_flush(uint8_t itf);
void     tud_task(void);
#endif
