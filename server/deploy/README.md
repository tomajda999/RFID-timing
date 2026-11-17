# Nasazení serveru na Raspberry Pi 3 / Ubuntu Server

Server běží jako služba systemd: spustí se sám po zapnutí, po pádu se
restartuje a databáze je v `/var/lib/casomira/casomira.db`.

## 1. Operační systém

**Raspberry Pi 3** – v [Raspberry Pi Imager](https://www.raspberrypi.com/software/)
zvol **Raspberry Pi OS Lite (64-bit)**. V nastavení Imageru (ozubené kolo /
„Edit settings“) vyplň:
- hostname (např. `casomira`), uživatele a heslo,
- Wi-Fi síť (nebo připoj Pi kabelem),
- zapni **SSH**.

Použij **64bitovou** verzi. Pro 32bitový systém nejsou hotové balíčky
knihovny `pydantic-core` (součást FastAPI) a na Pi 3 by se kompilovala
desítky minut. Ubuntu Server 24.04 (64-bit) pro Raspberry Pi funguje taky.

**Ubuntu Server** (22.04 nebo 24.04, na PC nebo VM) – žádná zvláštní příprava.

## 2. Instalace

Připoj se přes SSH (`ssh uzivatel@casomira.local` nebo na IP adresu) a spusť:

```bash
sudo apt-get update && sudo apt-get install -y git
git clone https://github.com/tomajda999/rfid-timing.git
cd rfid-timing
sudo bash server/deploy/install.sh
```

Když je repozitář soukromý, `git clone` se zeptá na jméno a heslo – místo
hesla zadej GitHub *personal access token*. Případně zkopíruj složku
z počítače: `scp -r RFID-timing uzivatel@casomira.local:`.

Skript na konci vypíše adresu webového rozhraní, adresu a heslo administrace
(vygeneruje se při první instalaci, je v `/etc/casomira.env`) a řádek pro `secrets.h`:

```
Server běží.
Webové rozhraní:
  http://192.168.1.50:8000
Administrace: http://192.168.1.50:8000/admin
  heslo: Xq3v…   (uloženo v /etc/casomira.env, změna: sudo nano /etc/casomira.env)

Do brana_start/secrets.h a brana_cil/secrets.h zapiš:
  #define SERVER_URL "http://192.168.1.50:8000/api/passages"
```

## 3. Pevná IP adresa

ESP32 se na server připojuje podle IP adresy, ta se proto nesmí měnit.

**Doporučeno:** v routeru nastav *rezervaci DHCP* (statický lease) pro MAC
adresu Pi/serveru.

Bez přístupu k routeru:
- **Raspberry Pi OS** (NetworkManager):
  ```bash
  nmcli connection show            # název připojení, např. "preconfigured"
  sudo nmcli connection modify "preconfigured" ipv4.method manual \
       ipv4.addresses 192.168.1.50/24 ipv4.gateway 192.168.1.1 ipv4.dns 192.168.1.1
  sudo nmcli connection up "preconfigured"
  ```
- **Ubuntu Server** (netplan): uprav `/etc/netplan/*.yaml`
  (`dhcp4: false`, `addresses: [192.168.1.50/24]`, `routes`, `nameservers`)
  a spusť `sudo netplan apply`.

## 4. Závod bez routeru: Pi jako Wi-Fi hotspot

Na trati obvykle není síť. Raspberry Pi může vytvořit vlastní Wi-Fi,
ke které se připojí brány i notebook/telefon s výsledky (Raspberry Pi OS):

```bash
sudo nmcli device wifi hotspot ifname wlan0 ssid casomira password "heslo-min-8-znaku"
sudo nmcli connection modify Hotspot connection.autoconnect yes
```

Pi má v hotspotu adresu **10.42.0.1** → v `secrets.h`:
`WIFI_SSID "casomira"`, `SERVER_URL "http://10.42.0.1:8000/api/passages"`.
Pi 3 má jen jedno Wi-Fi – v režimu hotspotu se k internetu připojí jen kabelem.

## 5. Čas na Raspberry Pi

Raspberry Pi nemá hodiny s baterií (RTC). Bez internetu má po zapnutí čas
z posledního vypnutí. Server z hodin počítá skutečný čas průchodu, proto:

- **před závodem** zkontroluj čas: `timedatectl` (řádek *System clock synchronized: yes*),
- bez internetu nastav čas ručně: `sudo date -s "2026-11-11 09:00:00"`,
- **nepřipojuj Pi k internetu během závodu** – synchronizace NTP by hodiny
  skokově posunula a časy závodníků, kteří startovali před skokem a doběhli
  po něm, by byly špatně,
- spolehlivé řešení: modul RTC (např. DS3231) za pár korun.

## 6. Správa služby

| akce | příkaz |
|---|---|
| stav | `systemctl status casomira` |
| log (živě) | `journalctl -u casomira -f` |
| restart | `sudo systemctl restart casomira` |
| nastavení (API klíč, heslo administrace, port) | `sudo nano /etc/casomira.env` a restart |
| aktualizace | `cd rfid-timing && git pull && sudo bash server/deploy/install.sh` |
| záloha databáze | `sudo sqlite3 /var/lib/casomira/casomira.db ".backup /home/$USER/zaloha.db"` |
| stažení zálohy do PC | `scp uzivatel@casomira.local:zaloha.db .` |

Aktualizace databázi nemaže (starší databáze se při startu automaticky převede
– dosavadní průjezdy a závodníci přejdou do „Závodu 1“). Další závod se zakládá
v administraci (záložka Závody → Aktivovat), nová databáze není potřeba.
Úplně prázdná databáze:
```bash
sudo systemctl stop casomira
sudo mv /var/lib/casomira/casomira.db /var/lib/casomira/zavod-$(date +%F).db
sudo rm -f /var/lib/casomira/casomira.db-wal /var/lib/casomira/casomira.db-shm
sudo systemctl start casomira
```

## 7. Když se ESP32 nepřipojí

1. Z jiného počítače ve stejné síti: `curl http://IP:8000/api/status` – musí vrátit JSON.
2. Ubuntu: běží firewall? `sudo ufw status` → `sudo ufw allow 8000/tcp`
   (instalační skript to dělá sám, když je ufw zapnutý).
3. ESP32 a server musí být ve stejné síti; ESP32-C3 umí jen 2,4 GHz Wi-Fi.
4. Výpis ESP32 v Serial Monitoru: `server nedostupný` = špatná IP/síť/firewall,
   `špatný API klíč` = nesouhlasí `SERVER_API_KEY` a `CASOMIRA_API_KEY`.

## Odinstalace

```bash
sudo systemctl disable --now casomira
sudo rm -rf /etc/systemd/system/casomira.service /opt/casomira /etc/casomira.env
sudo systemctl daemon-reload
# databáze: sudo rm -rf /var/lib/casomira   (smaže všechna data!)
```
