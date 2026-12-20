#ifndef C5_SERIAL_CLI_H
#define C5_SERIAL_CLI_H

#include <stdbool.h>
#include <stddef.h>

void serial_cli_init(void);
/* Returns true if serial had RX activity within the last 250 ms. */
bool serial_cli_poll(void);
/* Atomically mirror one JSON event line to any serial port in RPC mode (non-blocking). */
void serial_cli_emit_event(const char *line, size_t len);

#endif
