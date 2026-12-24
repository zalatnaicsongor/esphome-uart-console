#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
void terminal_tick(void);
void terminal_stop(void);
void terminal_set_busy(bool busy);
#ifdef __cplusplus
}
#endif
