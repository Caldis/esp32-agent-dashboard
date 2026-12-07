#pragma once
#include <stdint.h>
typedef int BaseType_t;
#define pdPASS 1
typedef void (*TaskFunction_t)(void *);
static inline BaseType_t xTaskCreate(TaskFunction_t fn, const char *n, uint32_t st, void *arg, unsigned prio, void *h) {
    (void)n; (void)st; (void)prio; (void)h;
    if (fn) fn(arg);
    return pdPASS;
}
static inline void vTaskDelete(void *h) { (void)h; }
