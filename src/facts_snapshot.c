#include "facts_snapshot.h"

#include "freertos/FreeRTOS.h"

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static system_facts_t s_snapshot;  // Nullstilt til første publisering. Det gir strengest resultat.

void facts_publish(const system_facts_t *facts)
{
    portENTER_CRITICAL(&s_lock);
    s_snapshot = *facts;
    portEXIT_CRITICAL(&s_lock);
}

void facts_read(system_facts_t *copy)
{
    portENTER_CRITICAL(&s_lock);
    *copy = s_snapshot;
    portEXIT_CRITICAL(&s_lock);
}
