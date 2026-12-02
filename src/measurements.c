#include "measurements.h"

#include <inttypes.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"

#include "event_time.h"
#include "interlocks.h"
#include "oxynor.h"
#include "random_bytes.h"
#include "remote_io_limits.h"

// Webserveren og hovedløkken bruker disse samtidig.
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_complete_seq;
static bool s_any_sent;
static uint32_t s_highest_sent_seq;
static bool s_gateway_tried;
static bool s_complete_ack_received;
static event_time_t s_ack_time;

static char s_boot_id[9];           // Endres bare i measurements_start()
// Bare hovedløkken bruker disse
static uint32_t s_seq_increased_s;
static uint32_t s_counted_read_count[SENSOR_COUNT];  // read_count da complete_seq sist økte

void measurements_start(void)
{
    uint32_t random;
    random_bytes(&random, sizeof(random));
    snprintf(s_boot_id, sizeof(s_boot_id), "%08" PRIx32, random);
}

static bool any_sensor_required(const system_facts_t *facts)
{
    for (int sensor = 0; sensor < SENSOR_COUNT; sensor++) {
        if (sensor_is_required(facts, sensor)) {
            return true;
        }
    }
    return false;
}

// BESKYTTER MOT: En gammel eller mislykket avlesning får et nytt nummer.
// UTEN DETTE:    Gatewayen kan kvittere for en komplett måling som ikke finnes.
// Alle påkrevde sensorer må være lest og ferske nå, og minst én må ha en ny avlesning.
// Samme forriglinger avgjør om dataene sendes i målesvaret.
static bool has_new_complete_reading(const system_facts_t *facts)
{
    bool any_new = false;
    for (int sensor = 0; sensor < SENSOR_COUNT; sensor++) {
        if (!sensor_is_required(facts, sensor)) {
            continue;
        }
        if (interlocks_any_blocking_for_sensor(GROUP_MEASUREMENT, sensor, facts)) {
            return false;
        }
        if (facts->sensors[sensor].read_count != s_counted_read_count[sensor]) {
            any_new = true;
        }
    }
    return any_new;
}

// Når ingen sensor er påkrevd, øker nummeret jevnt. Da kan gatewayen kvittere, også i prøvetiden
// når den eneste sensoren var nede før OTA. Uten sensorer i bruk er ikke kortet klart for drift.
static bool should_increase_seq(const system_facts_t *facts)
{
    if (!any_sensor_required(facts)) {
        return facts->uptime_s - s_seq_increased_s >= BENCH_SEQ_INTERVAL_S;
    }
    return has_new_complete_reading(facts);
}

void measurements_update(system_facts_t *facts)
{
    oxynor_update_facts(&facts->sensors[SENSOR_OXYNOR]);

    bool increase_seq = should_increase_seq(facts);
    if (increase_seq) {
        s_seq_increased_s = facts->uptime_s;
        for (int sensor = 0; sensor < SENSOR_COUNT; sensor++) {
            s_counted_read_count[sensor] = facts->sensors[sensor].read_count;
        }
    }

    portENTER_CRITICAL(&s_lock);
    if (increase_seq) {
        s_complete_seq++;
    }
    event_time_t ack_time = s_ack_time;
    facts->gateway.complete_ack_received = s_complete_ack_received;
    facts->gateway.tried_since_boot = s_gateway_tried;
    portEXIT_CRITICAL(&s_lock);

    facts->gateway.ack_age = age_of(ack_time);
}

const char *measurements_boot_id(void)
{
    return s_boot_id;
}

uint32_t measurements_take_seq(void)
{
    portENTER_CRITICAL(&s_lock);
    uint32_t seq = s_complete_seq;
    s_any_sent = true;
    s_highest_sent_seq = seq;
    portEXIT_CRITICAL(&s_lock);
    return seq;
}

void measurements_get_ack_facts(ack_request_facts_t *facts)
{
    facts->boot_id = s_boot_id;
    portENTER_CRITICAL(&s_lock);
    facts->any_sent = s_any_sent;
    facts->highest_sent_seq = s_highest_sent_seq;
    portEXIT_CRITICAL(&s_lock);
}

void measurements_note_gateway_try(void)
{
    portENTER_CRITICAL(&s_lock);
    s_gateway_tried = true;
    portEXIT_CRITICAL(&s_lock);
}

void measurements_accept_ack(uint32_t seq)
{
    event_time_t now = event_now();
    portENTER_CRITICAL(&s_lock);
    s_ack_time = now;
    if (seq > 0) {  // 0 betyr at ingen komplett måling var klar
        s_complete_ack_received = true;
    }
    portEXIT_CRITICAL(&s_lock);
}
