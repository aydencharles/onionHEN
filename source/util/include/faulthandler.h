#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void fault_handler_init(void (*cleanup_handler)(void));
void fault_handler_set_enabled(bool enabled);
bool fault_handler_is_enabled(void);

#ifdef __cplusplus
}
#endif
