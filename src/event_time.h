// Husker når noe skjedde, og gjør det om til en alder (age_t).

#pragma once

#include "esp_timer.h"
#include "system_facts.h"

// Nullstilt betyr at det aldri har skjedd.
typedef struct {
    bool has_happened;
    int64_t time_us;
} event_time_t;

static inline event_time_t event_now(void)
{
    return (event_time_t){.has_happened = true, .time_us = esp_timer_get_time()};
}

// Rundes opp, så avrunding aldri får noe til å se ferskere ut enn det er.
static inline age_t age_of(event_time_t event)
{
    if (!event.has_happened) {
        return (age_t){.known = false};
    }
    int64_t age_us = esp_timer_get_time() - event.time_us;
    return (age_t){.known = true, .seconds = (uint32_t)((age_us + 999999) / 1000000)};
}
