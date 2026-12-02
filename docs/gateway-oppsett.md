# Oppsett av gatewayen (Node-RED)

Denne filen er for den som setter opp gatewayen i Node-RED. Den forklarer hva kortet sender, hvordan gatewayen skal kvittere, og hvordan Node-RED regner om verdiene.

Kortet sender **rå data**. Node-RED tolker alt: byterekkefølge, skalering, enhet og hva som er en rar verdi.

| Kortet gjør | Node-RED gjør |
|---|---|
| Leser OXYnor over RS485, med tidsgrense og et nytt forsøk | Setter sammen registrene til flyttall (CDAB) |
| Sender rå registre (0–65535) | Vet hva hvert register betyr, og hvilken enhet det har |
| Sier om avlesningen lyktes, og hvor gammel den er | Avgjør om en verdi er rimelig, og varsler |
| Sender aldri gamle eller mislykkede data som nye | Lagrer historikk og lager alarmer |
| Teller kvitteringer for å godkjenne ny firmware | Henter målinger og sender `ack` |

> **Status:** OXYnor er lagt inn i firmwaren, men er ikke testet fra kortet ennå. Verdiene under er hentet fra testen gjennom USR-M100 (25.11.2026). ADS1115 (ES-5 og andre 4–20 mA-sensorer) er ikke lagt til ennå.

---

## 1. Koble til kortet

| Innstilling | Fabrikkverdi |
|---|---|
| IP | `192.168.50.2` |
| Nettmaske | `255.255.255.0` |
| Gateway (ruter) | `192.168.50.1` |
| Brukernavn | `admin` |
| Passord | Lages tilfeldig ved første oppstart. Vises i USB-loggen det første minuttet etter hver oppstart, helt til det er byttet. |

- Bytt passord og IP på kortets webside (`http://<kortets IP>/`). Kortet må startes på nytt før ny IP gjelder.
- Brukernavn: maks 32 tegn og ingen `:`. Passord: maks 64 tegn. Bruk bare vanlige ASCII-tegn, ikke æ, ø eller å. Klienter koder slike tegn ulikt i Basic Auth.
- Har du mistet IP-en: hold BOOT inne i 5 s for å bruke den lagrede IP-en, eller i 15 s for å bruke fabrikk-IP-en.

---

## 2. Hente målinger

```
GET http://<kortets IP>/api/v1/measurements?ack=<ack fra forrige svar>
Authorization: Basic <base64 av brukernavn:passord>
```

| Krav | Verdi | Hvorfor |
|---|---|---|
| Hvor ofte | **Hvert 10. sekund** (aldri sjeldnere enn hvert 30. sekund) | Kortet krever en kvittering som er høyst 60 s gammel. Hvert 30. sekund tåler at én forespørsel går tapt. |
| Tidsgrense per forespørsel | 3 s | Kortet svarer normalt på under ett sekund. Uten tidsgrense blir en forespørsel til et kort uten strøm hengende. |
| Forespørsler samtidig | Én | Webserveren har bare én task. |
| Ved feil | Vent 2 s, så 4, 8 … opptil 60 s | Hindrer at gatewayen hamrer på et kort som starter på nytt. |

Kortet sender data oftere enn sensoren måler. OXYnor leses hvert 2. sekund, og sensoren oppdaterer bare verdiene i sitt eget måleintervall (register 3497/3499). Det gir derfor ikke ferskere data å hente oftere enn hvert 2. sekund.

### Viktig: gatewayen holder kortet i gang

- **Kortet starter på nytt hvis ingen har logget inn utenfra på 30 minutter.** Det er siste utvei hvis nettverket henger. Når gatewayen henter målinger jevnt, skjer det aldri.
- **Ny firmware godkjennes bare hvis gatewayen kvitterer** (se del 4). Står gatewayen stille under en OTA, går kortet tilbake til forrige firmware.
- **OTA stoppes hvis gatewayen ikke har kvittert de siste 60 s** (`OTA_REFUSED_GATEWAY_ACK_OLD`). Det kan overstyres med `force=1`, og kortet lagrer da at gatewayen ikke virket før OTA.

---

## 3. Svaret

Eksempel (registrene er funnet på ut fra verdiene som ble målt 25.11.2026):

```json
{
  "ack_result": { "status": "accepted", "reasons": [] },
  "boot_id": "3f9a01c2",
  "ack": "3f9a01c2-57",
  "uptime_ms": 123456,
  "fw": {
    "project": "remote-io", "version": "…", "git": "…",
    "elf_sha256": "…", "ota_state": "valid"
  },
  "sensors": {
    "oxynor": {
      "reasons": [],
      "ok": true,
      "read_count": 61,
      "first_register": 4895,
      "age_ms": 840,
      "registers": [0, 17529, 4864, 18352, 11776, 18385, 39322, 16843, 28836, 16817, 0, 17109]
    }
  }
}
```

| Felt | Betyr |
|---|---|
| `boot_id` | Nytt tilfeldig tall ved hver oppstart. Endres det, har kortet startet på nytt. Da er det et hull i dataene. |
| `ack` | Teksten gatewayen skal sende tilbake i **neste** forespørsel, etter at svaret er lagret. |
| `ack_result` | Hva kortet gjorde med `ack` fra **denne** forespørselen. Se del 4. |
| `fw.ota_state` | `valid` = godkjent firmware. `pending_verify` = ny firmware på prøve. Fortsett å hente målinger som vanlig. |
| `sensors.<navn>` | Bare sensorer som er i bruk, er med. **Mangler `oxynor`, er sensoren slått av i firmwaren.** Det betyr ikke at verdien er 0. |
| `ok` | `true` = `registers` er en gyldig og fersk avlesning. `false` = ikke bruk dataene. |
| `registers` | Rå registerverdier, ett tall per register, fra `first_register` og oppover. `null` når `ok` er `false`. Aldri 0 eller gamle data. |
| `age_ms` | Hvor gammel avlesningen er. Måletidspunkt ≈ tidspunktet svaret kom − `age_ms`. `null` når `ok` er `false`. |
| `read_count` | Antall leseforsøk siden oppstart, også de som feilet. |
| `reasons` | Hvorfor `ok` er `false`. Hver årsak har `code`, `measured`, `required`, `message` og `defined_in`. |

### Når `ok` er `false`

| `code` | Betyr | Sjekk |
|---|---|---|
| `SENSOR_NOT_READY` | Sensoren er ikke lest ennå etter oppstart | Normalt de første sekundene |
| `SENSOR_READ_FAILED` | Siste lesing feilet. `measured` sier hvorfor. | Se under |
| `SENSOR_STALE` | Lesetasken har ikke prøvd på over 3 leseintervaller (6 s) | Firmwarefeil. Meld fra. |

Teksten i `measured` for `SENSOR_READ_FAILED`:

| `measured` | Betyr | Sjekk |
|---|---|---|
| `timeout: sensoren svarte ikke …` | Ingen svar | Strøm til sensoren, bytt A og B, 19200 8N2 |
| `ugyldig svar: feil CRC, adresse eller lengde` | Støy, eller to enheter svarer | Kabel, skjerm, terminering, slave-adresse |
| `feilsvar fra sensoren (Modbus exception)` | Sensoren svarer, men avviser forespørselen | Adresse og antall registre |

Node-RED bør lagre manglende data som **manglende**, med koden fra `reasons`, og aldri som 0. Når det skal varsles, og etter hvor lang tid, avgjør Node-RED.

### Unngå dobbeltlagring

Kortet kan sende samme avlesning i flere svar. En avlesning er ny når `ok` er `true` og (`boot_id`, `read_count`) er nytt. Bruk det paret som nøkkel.

---

## 4. Kvittering (ack)

Kvitteringen sier til kortet: «Jeg har mottatt og **lagret** svaret.» Kortet bruker den til å vite at hele kjeden fra sensor til gateway virker. Den brukes særlig til å godkjenne ny firmware.

### Slik gjør gatewayen det

1. Første forespørsel etter at Node-RED har startet: `?ack=none`.
2. Les svaret og **lagre målingene**.
3. Når lagringen er ferdig: ta vare på `ack` fra svaret (for eksempel `3f9a01c2-57`).
4. Neste forespørsel: `?ack=3f9a01c2-57`.
5. Feilet lagringen: send `ack` fra det siste svaret som **ble** lagret, eller `none`.

**Kvitter aldri før svaret er lagret.** Da kan kortet godkjenne en firmware selv om dataene aldri kom fram.

### `ack_result.status`

| Status | Betyr | Hva gatewayen gjør |
|---|---|---|
| `accepted` | Kvitteringen er godtatt | Ingenting |
| `none` | Gatewayen sendte `ack=none` | Normalt ved første forespørsel |
| `missing` | `ack` mangler i URL-en | Rett gatewayen. Uten `?ack=` telles den ikke som gateway. |
| `rejected` | Kvitteringen er avvist. Årsaken står i `reasons`. | Se under. **Målingene i svaret er gyldige likevel.** |

| `code` ved `rejected` | Betyr |
|---|---|
| `ACK_REJECTED_BAD_FORMAT` | Ikke `none` og ikke `<boot_id>-<nummer>` |
| `ACK_REJECTED_OLD_BOOT` | Kvitteringen gjelder et svar fra før siste omstart. **Det er normalt én gang etter hver omstart.** Bruk den nye `ack` videre. |
| `ACK_REJECTED_NOT_SENT` | Nummeret er høyere enn det kortet har sendt. Gatewayen har blandet sammen to kort, eller laget nummeret selv. |

### Hva nummeret betyr

Nummeret etter bindestreken øker bare når **alle sensorene som kreves, har en ny, gyldig avlesning**. Når OXYnor feiler, står nummeret stille, selv om gatewayen får svar. Kortet ser da at gatewayen virker, men at det ikke finnes noen komplett måling å kvittere for. Gatewayen trenger ikke gjøre noe spesielt. Den sender bare `ack` fra siste lagrede svar, som vanlig.

### Etter en OTA

Ny firmware er på prøve (`ota_state = pending_verify`) i opptil 10 minutter. Den godkjennes blant annet når:
- gatewayen har kvittert de siste 60 s,
- gatewayen har kvittert for minst én komplett måling (nummer over 0),
- OXYnor har gitt en gyldig avlesning, hvis den virket før OTA,
- kortet har vært stabilt i 3 minutter.

Fortsett å hente målinger og kvittere som vanlig under en OTA. Kortet starter på nytt én gang (ny `boot_id`), og den første kvitteringen etterpå blir `ACK_REJECTED_OLD_BOOT`.

---

## 5. OXYnor: fra registre til verdier

Kortet leser 12 registre fra 4895 med funksjon 03 (slave 1, 19200 baud 8N2). Adressene brukes slik de står i OXYnor sin protokoll. De er ikke 1-baserte.

| Indeks i `registers` | Register | Innhold | Type | Målt 25.11.2026 (via M100) |
|---|---|---|---|---|
| 0–1 | 4895 | Trykk (hPa) | float32 CDAB | ca. 996 |
| 2–3 | 4897 | Referanseamplitude (µV) | float32 CDAB | ca. 90 150 |
| 4–5 | 4899 | Amplitude (µV) | float32 CDAB | ca. 107 100 |
| 6–7 | 4901 | Fase (°) | float32 CDAB | 25,45 |
| 8–9 | 4903 | Temperatur (°C) | float32 CDAB | 22,18 |
| 10–11 | 4905 | Oksygen (enheten står i register 2089) | float32 CDAB | 106,5 |

**CDAB** (Little-endian byte swap): Det første registeret i paret er den **lave** halvdelen, og det andre er den høye. Byterekkefølgen er testet mot registre med kjent verdi. Stol ikke på eksemplet i manualen.

Funksjonsnode i Node-RED:

```js
// Setter sammen to registre (CDAB) til et flyttall.
function cdab(low, high) {
    const bytes = Buffer.alloc(4);
    bytes.writeUInt16BE(high, 0);
    bytes.writeUInt16BE(low, 2);
    return bytes.readFloatBE(0);
}

const oxynor = msg.payload.sensors && msg.payload.sensors.oxynor;
if (!oxynor) {
    node.warn("OXYnor er ikke i bruk i firmwaren");
    return null;
}
if (!oxynor.ok) {
    // Lagre som manglende, med årsaken. Aldri som 0.
    msg.payload = { missing: true, reasons: oxynor.reasons.map(r => `${r.code}: ${r.measured}`) };
    return msg;
}

const r = oxynor.registers;
msg.payload = {
    boot_id: msg.payload.boot_id,
    read_count: oxynor.read_count,
    measured_at: Date.now() - oxynor.age_ms,
    pressure_hpa: cdab(r[0], r[1]),
    reference_amplitude_uv: cdab(r[2], r[3]),
    amplitude_uv: cdab(r[4], r[5]),
    phase_deg: cdab(r[6], r[7]),
    temperature_c: cdab(r[8], r[9]),
    oxygen: cdab(r[10], r[11]),   // Enheten: se register 2089 (åpent punkt)
};
return msg;
```

**Rask kontroll:** Trykket skal ligge rundt lufttrykket (ca. 950–1050 hPa), og temperaturen skal stemme med rommet. Får du tall som 2,5e+35, er rekkefølgen feil.

**Oksygen = −5** betyr at kalibreringsverdiene mangler (manualen, kap. 7.1.3). Det er ikke en feil på kortet, og Node-RED avgjør hva som skal skje.

### Ting kortet ikke leser

| Register | Innhold | Konsekvens for Node-RED |
|---|---|---|
| 2089 | Oksygenenhet | Enheten må stå fast i Node-RED. Les den én gang med Modbus Poll. |
| 4909 | Feilkode | Node-RED ser ikke sensorens egen feilkode. Si fra hvis den trengs. Da må kortet lese et lengre område eller gjøre en ekstra lesing. |
| 3497/3499 | Sensorens måleintervall | Bør være 2 s eller kortere. Ellers sender kortet samme verdi flere ganger. |

---

## 6. 4–20 mA-sensorer (ES-5) – ikke lagt til ennå

ADS1115 er ikke lagt inn i firmwaren. Når den kommer, skal kortet sende **strømmen i mA**. Node-RED skalerer den:

```
verdi = (mA − 4) / 16 × måleområde
```

| ES-5-variant | Måleområde |
|---|---|
| ES-5-1 | 0–10 mS/cm |
| ES-5-2 | 0–100 mS/cm |
| ES-5-3 | 0–1000 mS/cm |

- Varianten står på etiketten. Den er ikke avklart ennå.
- Strøm utenfor 4–20 mA, for eksempel 0 mA ved kabelbrudd eller feil polaritet, sendes videre uendret. **Node-RED avgjør hva som er feil.** NAMUR NE43 er en vanlig regel: under 3,6 mA eller over 21 mA er feil.
- Gjennom M100 kom AI1 i µA (3999 ≈ 4,0 mA). Kortet sender i mA, så ikke bruk den samme omregningen.

---

## 7. Nettverk

- **Ping:** Kortet pinger gateway-PC-en (adressen den sist hentet målinger fra) hvert 60. sekund. Windows-brannmuren blokkerer ping som standard. Slå på «File and Printer Sharing (Echo Request – ICMPv4-In)». Ping trengs bare som bevis på at nettet virker under en OTA, før gatewayen har kvittert. Uten ping er det likevel lurt at gatewayen kvitterer raskt etter en omstart.
- Står gatewayen i et annet subnett, pinger kortet også ruteren.
- Kortet har fast IP og bruker ikke DHCP.

---

## 8. Sjekkliste

- [ ] Gatewayen henter `/api/v1/measurements` hvert 10. sekund, med tidsgrense på 3 s
- [ ] Basic Auth står i HTTP-noden sine credentials, ikke i en funksjonsnode eller i flyten
- [ ] Første forespørsel sender `ack=none`
- [ ] `ack` lagres **etter** at målingene er lagret, og sendes i neste forespørsel
- [ ] `ok: false` lagres som manglende data med årsakskode, aldri som 0
- [ ] Dobbeltlagring hindres med (`boot_id`, `read_count`)
- [ ] En ny `boot_id` registreres som omstart, så hullet i dataene vises
- [ ] Flyttallene settes sammen som CDAB, og trykk og temperatur er kontrollert
- [ ] Oksygenenheten (register 2089) er lest og satt fast i Node-RED
- [ ] Gateway-PC-en svarer på ping
- [ ] Testet med `python scripts/gateway_test.py <IP>`, som gjør det samme som gatewayen skal gjøre

## Åpne punkter

- Teste OXYnor fra kortet. Firmwaren er ikke testet mot sensoren ennå.
- Oksygenenhet (register 2089) og om feilkoden (4909) trengs.
- ES-5-variant og hvordan ADS1115 skal kobles til.
- Hvor gatewayen lagrer data, og hvilke alarmer den skal ha.
