# Remote-IO

ESP-IDF-firmware for Waveshare ESP32-S3-ETH, bygget med PlatformIO.

## Målet
> **Kortet skal sende Modbus- og AI-data pålitelig videre over Ethernet. Det skal ha høy oppetid, og så langt det er mulig skal feilen aldri ligge hos kortet. All tolkning skjer i Node-RED.**

En juniorutvikler skal også forstå hvorfor noe stoppes, uten å lese koden.

| Kortet (denne koden) | Node-RED (ikke i dette repoet) |
|---|---|
| Leser ADS1115 og Modbus RTU med tidsgrenser og nye forsøk | Vet hvilken type hver sensor er |
| Sender strøm i mA og rå Modbus-registre | Tolker strøm, register, datatype, byterekkefølge, skalering og enhet |
| Viser om avlesningen lyktes, og hvor gammel den er | Avgjør hva som er en rar verdi, og avviser eller varsler |
| Sender aldri gamle eller mislykkede data som nye | Lagrer historikk og lager alarmer |
| Sørger for at én sensorfeil ikke stopper resten | Tolker strøm utenfor 4–20 mA, for eksempel ved kabelbrudd |
| Har watchdog, trygg OTA, rollback og tydelige feilmeldinger | Henter målinger og sender `ack` |

**Følg denne regelen når du vurderer en ny sjekk:**
- Er det et spørsmål om **kortet klarte å lese og sende riktige data**? Da hører det hjemme på kortet.
- Er det et spørsmål om **hva dataene betyr, eller om verdien er rimelig**? Da hører det hjemme i Node-RED. **Kortet skal verken stoppe verdien eller sende et varsel om den.**
- Andre sperrer brukes bare når fortsettelse kan gi ødelagt firmware, uønsket tilgang, ødelagte innstillinger eller at noen stenges ute.
- **Regler for nye innstillinger skal aldri gjøre lagrede innstillinger ugyldige.**

## Kommandoer
- Bygg: `pio run`
- Bygg regeltesten uten å flashe: `pio test -f test_rules --without-uploading --without-testing`
- Kjør regeltesten på kortet: `pio test -f test_rules -v`. **Testen erstatter appen.** Flash den på nytt med `pio run -t upload`.
- Finnes ikke `pio` i PATH, bruk `~/.platformio/penv/Scripts/pio.exe`.
- Er `sdkconfig.defaults` endret, må `sdkconfig.waveshare_esp32_s3_eth` slettes før neste bygg. Flytt egne menuconfig-endringer til `sdkconfig.defaults` først.
- Melder PlatformIO `Couldn't find target config`: vent til ingen andre bygg kjører (for eksempel PlatformIO i VS Code), slett `.pio/build/waveshare_esp32_s3_eth` og bygg på nytt.
- Feiler `unity.o` med `'float' and 'NoneType'` når en test bygges, har trolig PlatformIO i VS Code slettet Unity fra `.pio/libdeps`. Sett `PLATFORMIO_LIBDEPS_DIR` til en midlertidig mappe utenfor prosjektet i terminalen, og bygg på nytt.
- Test som gateway: sett `REMOTE_IO_PASSWORD` og kjør `python scripts/gateway_test.py 192.168.50.2`.

## Slik henger firmwaren sammen
- Hovedløkken i `src/main.c` samler fakta fra modulene og publiserer en kopi i `facts_snapshot`. Andre tasker leser bare kopien.
- Alle endepunktene går gjennom `check_and_handle()` i `src/web_server.c`, som sjekker innlogging og CSRF.
- NVS-nøklene og formatene i `src/settings.h` og `src/ota_info.h` er **låst**. Nye felt i innstillingene må få nye nøkler. NVS slettes aldri automatisk.
- En sensor som ikke virket før OTA, kreves ikke i prøvetiden. Godkjenningen, fristen og `complete_seq` må bruke samme `sensor_is_required()`. Ellers kan en sensor som er nede, skjule en firmwarefeil, så kortet venter for alltid.
- Regler, OTA, nettverk og webside er skrevet, men sensorene leses ikke ennå. ADS1115 og RS485/OXYnor mangler, så kortet er ikke klart for drift.

## Språk og arbeidsmåte
- Skriv svar, kommentarer og meldinger på enkel norsk. Kodenavn og årsakskoder er på engelsk.
- **Lesbarhet går foran få linjer**, også når en generell instruks ber om kortest mulig kode.
- Ikke flash, commit, push eller slett data uten at brukeren ber om det.
- Ikke si at noe er testet på kortet når det ikke er det. Ikke gjett sensorverdier.
- Ikke oppgrader fra `espressif32 @ 6.13.0` (ESP-IDF 5.5.3). ESP-IDF 6.x har flyttet W5500-driveren.

## Seks regler for koden

### 1. Én oversikt over forriglinger
Alt som kan stoppe noe, har én rad i `components/remote_io_rules/interlocks.c`. Beslutninger, feilmeldinger, logg og status bruker den samme tabellen. Ikke lag en egen liste ved siden av.

Når en forrigling legges til eller endres, må **tabellen, testen i `tests/test_rules/` og kommentarene oppdateres sammen**. Det skal gjøres **før** koden som bruker den tas i bruk. Oppskriften står øverst i `interlocks.c`.

Bruk én liten funksjon per sjekk, navn med enhet (`_S`, `_MS`, `_BYTES`) og tidlig retur. Unngå nestede betingelser, smarte makroer og generelle rammeverk. `LIMIT()` er den eneste makroen med slik logikk.

### 2. Ingen stille avvisninger
- Bruk `interlock_report()` eller `interlock_report_group()` hver gang noe stoppes. Ta med **alle** årsakene, ikke bare den første.
- Bruk `interlock_log_changes()` for tilstander som varer. Forespørsler som avvises, logges hver gang.
- Er målt verdi ukjent, skriv `ikke målt` og årsaken.
- Passord og `Authorization` skal aldri ligge i `system_facts_t`, logg eller svar. Vis bare lengden på passordet, og `mangler` eller `ugyldig` ved innloggingsfeil.
- Eneste unntak er callbacken for OTA-fristen. Den kan ikke bruke låser, så den logger bare koden med `ESP_EARLY_LOGE`.

### 3. Ett sted å spørre «hvorfor»
Beslutninger og visning bruker samme `interlocks_evaluate()` og `system_facts_t`. Lag aldri egen logikk bare for visning. Nullstilte fakta skal alltid gi det strengeste resultatet.

### 4. Kommentarer som forklarer hvorfor
Hver sjekk og hvert feilhåndteringsløp har `BESKYTTER MOT:` og `UTEN DETTE:`. De beskriver en reell feil og konsekvensen. Ikke gjenta det koden allerede viser.

### 5. Alle grenser på ett sted
Alle terskler, tidsgrenser og intervaller i firmwaren ligger i `components/remote_io_rules/include/remote_io_limits.h`, med en begrunnelse. Verdiene må være enkle tall, så `LIMIT()` viser dem riktig. Bruk `_Static_assert` når grenser henger sammen. Filen må ikke hete `limits.h`, siden den da skjuler C sin egen `<limits.h>`.

### 6. Bruk det plattformen allerede har
Bruk ESP-IDF eller Espressifs komponenter for rollback, bildekontroll, watchdog, Ethernet-link, ping, HTTP, JSON, NVS og Modbus. Finner du egen kode som plattformen dekker, **si fra og foreslå den innebygde løsningen før du bytter**.
