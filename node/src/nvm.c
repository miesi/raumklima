// Settings writes with a count (README "Node status and wear counters").
#include "nvm.h"

#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>

static atomic_t writes;   // main thread, BSEC thread and shell write settings

int nvm_save(const char *key, const void *value, size_t len)
{
    atomic_inc(&writes);
    return settings_save_one(key, value, len);
}

uint32_t nvm_writes_since_start(void)
{
    return (uint32_t)atomic_get(&writes);
}
