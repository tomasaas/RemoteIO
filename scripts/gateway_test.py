"""Testprogram som oppfører seg som gatewayen.

Det henter målinger og sender ack fra forrige svar i neste forespørsel. Slik må
også det virkelige gateway-programmet gjøre. Her skrives svaret bare ut. En
virkelig gateway må lagre svaret FØR den kvitterer for det.

Bruk i PowerShell:
    $env:REMOTE_IO_PASSWORD = "passordet fra USB-loggen"
    python scripts/gateway_test.py
    python scripts/gateway_test.py 192.168.50.2 --username admin

Stopp med Ctrl+C. Passordet leses fra en miljøvariabel, så det ikke havner i
kommandohistorikken til programmet eller i Git.
"""

import argparse
import base64
import http.client
import json
import os
import sys
import time
import urllib.error
import urllib.request

POLL_INTERVAL_S = 10     # Må være høyst 30 s, siden kortet krever en ack som er høyst 60 s gammel
REQUEST_TIMEOUT_S = 3    # Kortet svarer normalt på under ett sekund
FIRST_BACKOFF_S = 2
MAX_BACKOFF_S = 60


def fetch_measurements(address, authorization, ack):
    request = urllib.request.Request(
        f"http://{address}/api/v1/measurements?ack={ack}",
        headers={"Authorization": authorization},
    )
    with urllib.request.urlopen(request, timeout=REQUEST_TIMEOUT_S) as response:
        return json.load(response)


def print_reasons(reasons):
    for reason in reasons:
        print(f"    {reason['code']}: {reason['message']}")
        print(f"      målt={reason['measured']}  krav={reason['required']}")
        print(f"      definert i {reason['defined_in']}")


def print_http_error(error):
    print(f"AVVIST: HTTP {error.code}")
    # BESKYTTER MOT: Et feilsvar som ikke er JSON, for eksempel fra en annen enhet på samme IP.
    # UTEN DETTE:    Testen stopper uten å vise hva som er galt.
    try:
        print_reasons(json.load(error)["reasons"])
    except (ValueError, KeyError, TypeError):
        print("    Svaret mangler årsaker. Sjekk at adressen er riktig.")


def main():
    parser = argparse.ArgumentParser(description="Hent målinger og send ack, som gatewayen")
    parser.add_argument("address", nargs="?", default="192.168.50.2", help="IP-en til kortet")
    parser.add_argument("--username", default="admin")
    arguments = parser.parse_args()

    password = os.environ.get("REMOTE_IO_PASSWORD")
    if not password:
        sys.exit("Sett miljøvariabelen REMOTE_IO_PASSWORD først. Se øverst i filen.")
    login = f"{arguments.username}:{password}".encode()
    authorization = "Basic " + base64.b64encode(login).decode()

    ack = "none"
    backoff_s = FIRST_BACKOFF_S
    while True:
        try:
            answer = fetch_measurements(arguments.address, authorization, ack)
            result = answer["ack_result"]
            firmware = answer["fw"]
            print(f"{time.strftime('%H:%M:%S')}  sendte ack={ack}: {result['status']}  "
                  f"oppetid={answer['uptime_ms'] / 1000:.0f} s  fw={firmware['git']} ({firmware['ota_state']})  "
                  f"sensorer={answer['sensors']}")
            print_reasons(result["reasons"])
            ack = answer["ack"]  # Svaret er lest, så neste forespørsel kvitterer for det
            backoff_s = FIRST_BACKOFF_S
            wait_s = POLL_INTERVAL_S
        except urllib.error.HTTPError as error:
            print_http_error(error)
            wait_s = backoff_s
            backoff_s = min(backoff_s * 2, MAX_BACKOFF_S)
        except (OSError, http.client.HTTPException, ValueError, KeyError) as error:
            # OSError dekker tidsavbrudd, avvist forbindelse og strømbrudd på kortet.
            print(f"{time.strftime('%H:%M:%S')}  INGEN GYLDIG KONTAKT: {error}. Prøver igjen om {backoff_s} s.")
            wait_s = backoff_s
            backoff_s = min(backoff_s * 2, MAX_BACKOFF_S)
        time.sleep(wait_s)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\nStoppet")
