// Settings writes with a count (README "Node status and wear counters").
#pragma once

#include <stddef.h>
#include <stdint.h>

// settings_save_one() and +1 on the count of NVM writes since the start
int nvm_save(const char *key, const void *value, size_t len);
uint32_t nvm_writes_since_start(void);
