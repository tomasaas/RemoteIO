// =============================================================================
// ALLE GRENSER I FIRMWAREN
// =============================================================================
// Terskler, tidsgrenser og intervaller skal bare stå her.
//
// - Verdiene må være enkle tall uten regnestykker. LIMIT() i interlocks.c skriver
//   tallet rett inn i feilmeldingen, så et regnestykke ville blitt vist som tekst.
// - Navnet slutter med enheten: _S (sekunder), _MS (millisekunder), _BYTES (byte).
// - Grenser for måleverdier, for eksempel 4–20 mA, skal ikke stå her. De hører til Node-RED.
// - Filen heter ikke limits.h. Da ville den skjult C sin egen <limits.h>, som
//   FreeRTOS bruker, og INT_MAX ville manglet.
// =============================================================================

#pragma once

// ---- Watchdog og hovedløkke ----
// Lenger enn den tregeste normale runden i en overvåket task. Må måles på kortet.
#define WATCHDOG_TIMEOUT_S             10
// Ofte nok til at BOOT-knappen og LED-en reagerer med en gang.
#define MAIN_LOOP_INTERVAL_MS          100
// Så lenge kortet venter med omstart, slik at HTTP-svaret rekker fram.
#define RESTART_DELAY_MS               1000

// ---- Prøvetid for ny firmware ----
// Gir tid til oppstart, første kvittering og 3 minutter stabil drift, med god margin.
// Må være minst det dobbelte av målt oppstartstid pluss TRIAL_STABLE_S.
#define TRIAL_DEADLINE_S               600
// Ett minutt før fristen, så årsaken rekker å bli lagret før omstart.
#define TRIAL_REASON_SAVE_S            540
// Lenge nok til å oppdage feil som kommer rett etter oppstart.
#define TRIAL_STABLE_S                 180
// 24 timer. Gir tid til å rette en kabelfeil, men en firmwarefeil som ligner
// på en frakoblet kabel, kan ikke stenge dere ute for alltid.
#define TRIAL_NO_CONTACT_MAX_S         86400
// Begrenser flash-slitasje hvis lagring av godkjenningen feiler flere ganger.
#define APPROVAL_RETRY_S               10

// ---- Gateway og sensorer ----
// Gatewayen spør minst hvert 30. sekund. 60 s tåler at én forespørsel mangler.
#define GATEWAY_ACK_MAX_AGE_S          60
// Samme grense som for gatewayen: viser at sensoren virket rett før OTA.
#define SENSOR_BEFORE_OTA_MAX_AGE_S    60
// En måling er gammel når flere leseforsøk på rad har uteblitt.
#define SENSOR_STALE_INTERVALS         3

// Når ingen sensor er påkrevd, øker complete_seq så ofte, så gatewayen kan kvittere. Det gjelder
// på benken uten sensorer, og i prøvetiden når alle sensorene i bruk var nede før OTA.
#define BENCH_SEQ_INTERVAL_S           1

// ---- OXYnor (Modbus RTU på RS485) ----
// Samme scan rate som i testen med Modbus Poll. Produsenten sier: ikke spør oftere enn
// sensorens eget måleintervall (register 3497/3499), siden verdiene bare oppdateres da.
#define OXYNOR_READ_INTERVAL_MS        2000
// Samme som i testen gjennom USR-M100. Et svar på 12 registre tar ca. 15 ms ved 19200 baud.
#define MODBUS_RESPONSE_TIMEOUT_MS     1000
// Ett nytt forsøk tåler et tapt svar uten å forsinke neste avlesning merkbart.
#define MODBUS_READ_ATTEMPTS           2
// Lesetasken bruker lite stack selv. Modbus-stacken har egen task. Må måles på kortet.
#define SENSOR_TASK_STACK_BYTES        4096
// Høyere enn webserveren, så nettrafikk ikke forsinker målingene.
#define SENSOR_TASK_PRIORITY           5

// ---- Selvtest, W5500 og ping ----
// Ofte nok til at resultatet alltid er ferskere enn SELF_TEST_MAX_AGE_S.
#define SELF_TEST_INTERVAL_S           60
// Må være kortere enn WATCHDOG_TIMEOUT_S, så en treg selvtest ikke starter kortet på nytt.
#define SELF_TEST_TIMEOUT_S            5
// Lengre enn ett intervall pluss timeout, men for kort til å skjule to feil på rad.
#define SELF_TEST_MAX_AGE_S            90
// Status er normalt 2-3 kB. Et større svar er en feil og skal ikke fylle minnet.
#define SELF_TEST_RESPONSE_MAX_BYTES   8192
// HTTP-klienten trenger mer enn standard. Må måles på kortet.
#define SELF_TEST_STACK_BYTES          6144
// Lavere enn webserveren, siden selvtesten venter på den.
#define SELF_TEST_TASK_PRIORITY        3
// Ofte nok til å oppdage feil, men uten å belaste SPI-bussen merkbart.
#define W5500_CHECK_INTERVAL_S         5
#define PING_INTERVAL_S                60
// Et svar på lokalnettet kommer normalt på noen få millisekunder.
#define PING_TIMEOUT_MS                1000
// Gjelder begge bevis på at nettet virker: ping-svar og innlogget forespørsel utenfra.
#define PING_MAX_AGE_S                 90

// ---- Krasjvern og omstart ----
// Tåler noen enkeltkrasj, men stopper en krasjløkke.
#define CRASH_LIMIT                    5
// Har kortet gått så lenge uten krasj, regnes neste krasj som en ny feil.
#define CRASH_STABLE_S                 600
// 30 minutter. Siste utvei fra produksjonsguiden, ikke vanlig reconnect.
#define NO_CONTACT_RESTART_S           1800

// ---- OTA-opplasting ----
// En PC på lokalnettet sender data hele tiden. Så lang pause betyr brutt opplasting.
#define OTA_RECEIVE_TIMEOUT_S          15

// ---- BOOT-knappen ----
// Lenge nok til at et uhell ikke endrer IP-en.
#define BOOT_RECOVERY_HOLD_MS          5000
// Så mye lenger enn 5 s at man rekker å slippe når LED-en blir sterkt blå.
#define BOOT_FACTORY_HOLD_MS           15000

// ---- Innlogging og webside ----
// Passordet gir tilgang til å bytte firmware. Det finnes ingen minstelengde, siden utvikleren
// velger den. Bytt til et sterkt, unikt passord på hvert kort før levering.
// Plassen i NVS. Formatet er låst, så disse to kan ikke endres etter utrulling.
#define PASSWORD_MAX_LENGTH            64
#define USERNAME_MAX_LENGTH            32
// 16 tegn med 32 mulige verdier hver gir 80 tilfeldige bit.
#define GENERATED_PASSWORD_LENGTH      16
// USB-loggen kobler seg ofte til litt etter oppstart. Derfor gjentas passordet en stund.
#define PASSWORD_PRINT_INTERVAL_S      10
#define PASSWORD_PRINT_DURATION_S      60
// HTTP-svar lages med mye tekst på stacken. Må måles på kortet.
#define HTTP_STACK_BYTES               8192
// Lavere enn sensortaskene, så nettrafikk ikke forsinker målingene.
#define HTTP_TASK_PRIORITY             4
// Nok til gatewayen og et par nettlesere. Hver klient bruker minne.
#define HTTP_MAX_OPEN_SOCKETS          7
// Webserveren har én task, så en treg klient må ikke blokkere lenge.
#define HTTP_SOCKET_TIMEOUT_S          5
// Alle innstillingene er under 500 byte.
#define SETTINGS_BODY_MAX_BYTES        1024
// Litt mer enn en app-partisjon. Større forespørsler brytes i stedet for å leses ferdig.
#define HTTP_DISCARD_MAX_BYTES         8388608
// Hvor ofte websiden henter ny status. Målte sekunder skal oppdateres hvert sekund.
#define WEB_REFRESH_MS                 1000

// ---- Sammenhenger mellom grensene ----
// BESKYTTER MOT: Noen endrer én grense uten å se at den henger sammen med en annen.
// UTEN DETTE:    Firmwaren bygges, men for eksempel kan årsaken bli lagret etter omstarten.
_Static_assert(MAIN_LOOP_INTERVAL_MS < WATCHDOG_TIMEOUT_S * 1000,
               "Hovedlokken ma vare raskere enn watchdog-fristen");
_Static_assert(SELF_TEST_TIMEOUT_S < WATCHDOG_TIMEOUT_S,
               "Selvtesten ma vare kortere enn watchdog-fristen");
_Static_assert(SELF_TEST_INTERVAL_S + SELF_TEST_TIMEOUT_S < SELF_TEST_MAX_AGE_S,
               "Selvtesten ma rekke a kjore for forrige resultat er for gammelt");
_Static_assert(PING_INTERVAL_S * 1000 + PING_TIMEOUT_MS < PING_MAX_AGE_S * 1000,
               "Ping ma rekke a kjore for forrige svar er for gammelt");
_Static_assert(TRIAL_STABLE_S < TRIAL_REASON_SAVE_S,
               "Stabil drift ma kunne oppnas for arsaken til rollback lagres");
_Static_assert(TRIAL_REASON_SAVE_S < TRIAL_DEADLINE_S,
               "Arsaken til rollback ma lagres for fristen utloper");
_Static_assert(APPROVAL_RETRY_S < TRIAL_DEADLINE_S,
               "Godkjenningen ma kunne proves pa nytt for fristen utloper");
_Static_assert(TRIAL_DEADLINE_S < TRIAL_NO_CONTACT_MAX_S,
               "Fristen ma vare kortere enn lengste tid uten kontakt");
_Static_assert(HTTP_SOCKET_TIMEOUT_S < OTA_RECEIVE_TIMEOUT_S,
               "Webserveren ma vakne flere ganger for OTA-fristen utloper");
_Static_assert(GENERATED_PASSWORD_LENGTH <= PASSWORD_MAX_LENGTH,
               "Et generert passord ma fa plass");
_Static_assert(SELF_TEST_TASK_PRIORITY < HTTP_TASK_PRIORITY,
               "Selvtesten ma ha lavere prioritet enn webserveren");
_Static_assert(BOOT_RECOVERY_HOLD_MS < BOOT_FACTORY_HOLD_MS,
               "BOOT for lagret IP ma vare kortere enn BOOT for fabrikk-IP");
_Static_assert(HTTP_TASK_PRIORITY < SENSOR_TASK_PRIORITY,
               "Webserveren ma ha lavere prioritet enn sensortaskene");
// esp-modbus venter i tillegg 150 ms etter en timeout (CONFIG_FMB_MASTER_TIMEOUT_COOLDOWN_MS).
// Det kan forsinke én runde litt, men SENSOR_STALE tillater flere intervaller.
_Static_assert(MODBUS_READ_ATTEMPTS * MODBUS_RESPONSE_TIMEOUT_MS <= OXYNOR_READ_INTERVAL_MS,
               "Alle forsokene ma rekke a bli ferdige innen ett leseintervall");
