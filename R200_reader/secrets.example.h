#pragma once

// VZOR přihlašovacích údajů.
// Zkopíruj tento soubor jako secrets.h a vyplň skutečné hodnoty.
// secrets.h je v .gitignore, takže se heslo nedostane do repozitáře.

#define WIFI_SSID      "nazev-site"
#define WIFI_PASSWORD  "heslo"

// Server časomíry (složka server/ v repozitáři). IP adresa počítače,
// na kterém server běží – ESP32 a počítač musí být ve stejné síti.
// Prázdné SERVER_URL = odesílání vypnuto.
#define SERVER_URL     "http://192.168.1.10:8000/api/passages"
#define SERVER_API_KEY ""   // stejný jako CASOMIRA_API_KEY na serveru (prázdné = bez klíče)
