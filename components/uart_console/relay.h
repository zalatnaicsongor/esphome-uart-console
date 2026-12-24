#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
bool relay_start(void);
uint32_t relay_private_ip(uint32_t *mask);
void relay_read_status(uint32_t *baud, bool *detecting);
void terminal_tick(void);
void terminal_stop(void);
#ifdef __cplusplus
}
#endif
