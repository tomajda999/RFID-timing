#!/usr/bin/env bash
# Instalace (i aktualizace) serveru časomíry jako služby systemd.
# Funguje na Raspberry Pi OS (Bookworm) i Ubuntu Server 22.04 / 24.04.
#
# Použití (z naklonovaného repozitáře):
#   sudo bash server/deploy/install.sh
#
# Co skript udělá:
#   1. nainstaluje balíčky python3-venv, sqlite3
#   2. vytvoří systémového uživatele "casomira" (bez přihlášení)
#   3. zkopíruje server do /opt/casomira a vytvoří tam Python venv
#   4. nainstaluje a spustí službu casomira.service (start i po restartu)
#   5. když běží firewall ufw, povolí port 8000
# Databáze je v /var/lib/casomira/casomira.db – opakované spuštění
# skriptu (aktualizace) ji nemaže.

set -euo pipefail

APP_DIR=/opt/casomira
APP_USER=casomira
PORT=8000
SERVER_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

if [[ $EUID -ne 0 ]]; then
  echo "Spusť skript přes sudo: sudo bash $0" >&2
  exit 1
fi

echo "==> Balíčky"
apt-get update -qq
apt-get install -y -qq python3 python3-venv python3-pip sqlite3 rsync curl >/dev/null

PY_OK=$(python3 -c 'import sys; print(sys.version_info >= (3, 9))')
if [[ $PY_OK != "True" ]]; then
  echo "Je potřeba Python 3.9 nebo novější (máš $(python3 --version))." >&2
  exit 1
fi

echo "==> Uživatel $APP_USER"
if ! id "$APP_USER" &>/dev/null; then
  useradd --system --no-create-home --shell /usr/sbin/nologin "$APP_USER"
fi

echo "==> Kopíruji server do $APP_DIR"
mkdir -p "$APP_DIR"
rsync -a --delete \
  --exclude venv --exclude __pycache__ --exclude '*.db*' --exclude tests --exclude deploy \
  "$SERVER_DIR"/ "$APP_DIR"/

echo "==> Python venv a závislosti (na Raspberry Pi 3 to může trvat pár minut)"
if [[ ! -x $APP_DIR/venv/bin/python ]]; then
  python3 -m venv "$APP_DIR/venv"
fi
"$APP_DIR/venv/bin/pip" install -q --upgrade pip
"$APP_DIR/venv/bin/pip" install -q -r "$APP_DIR/requirements.txt"
chown -R root:root "$APP_DIR"   # kód patří rootovi, služba ho jen čte

echo "==> Služba systemd"
install -m 0644 "$SERVER_DIR/deploy/casomira.service" /etc/systemd/system/casomira.service
if [[ ! -f /etc/casomira.env ]]; then
  cat > /etc/casomira.env <<'ENV'
# Nastavení serveru časomíry. Po změně: sudo systemctl restart casomira
# API klíč – když je vyplněný, brány ho musí posílat (SERVER_API_KEY v secrets.h)
CASOMIRA_API_KEY=
# CASOMIRA_PORT=8000
ENV
  chmod 600 /etc/casomira.env
fi
# heslo do administrace (/admin) – při první instalaci se vygeneruje náhodné
NEW_ADMIN_PASSWORD=""
if ! grep -q '^CASOMIRA_ADMIN_PASSWORD=' /etc/casomira.env; then
  NEW_ADMIN_PASSWORD=$(python3 -c 'import secrets; print(secrets.token_urlsafe(9))')
  {
    echo "# heslo do administrace (http://…:$PORT/admin)"
    echo "CASOMIRA_ADMIN_PASSWORD=$NEW_ADMIN_PASSWORD"
  } >> /etc/casomira.env
fi
systemctl daemon-reload
systemctl enable casomira.service >/dev/null
systemctl restart casomira.service

if command -v ufw >/dev/null && ufw status | grep -q "Status: active"; then
  echo "==> Firewall: povoluji port $PORT/tcp"
  ufw allow "$PORT/tcp" >/dev/null
fi

echo "==> Kontrola"
for _ in $(seq 1 20); do
  if curl -fsS "http://127.0.0.1:$PORT/api/status" >/dev/null 2>&1; then
    echo "Server běží."
    echo
    echo "Webové rozhraní:"
    for ip in $(hostname -I); do
      [[ $ip == *:* ]] && continue   # přeskočit IPv6
      echo "  http://$ip:$PORT"
    done
    echo "Administrace: http://$(hostname -I | awk '{print $1}'):$PORT/admin"
    if [[ -n $NEW_ADMIN_PASSWORD ]]; then
      echo "  heslo: $NEW_ADMIN_PASSWORD   (uloženo v /etc/casomira.env, změna: sudo nano /etc/casomira.env)"
    else
      echo "  heslo: viz CASOMIRA_ADMIN_PASSWORD v /etc/casomira.env"
    fi
    echo
    echo "Do brana_start/secrets.h a brana_cil/secrets.h zapiš:"
    echo "  #define SERVER_URL \"http://$(hostname -I | awk '{print $1}'):$PORT/api/passages\""
    exit 0
  fi
  sleep 1
done

echo "Server se nespustil. Log: journalctl -u casomira -n 50" >&2
exit 1
