"""Databáze časomíry (SQLite).

SQLite je jeden soubor, nepotřebuje žádný databázový server a pro desítky
až stovky zápisů za minutu bohatě stačí. Režim WAL dovolí číst (webové
rozhraní) a zároveň zapisovat (brány) bez vzájemného blokování.
"""

import sqlite3
from contextlib import closing

SCHEMA = """
-- Jeden řádek = jeden průchod závodníka jednou bránou (data z ESP32).
-- Klíč (gate, session, seq) je jednoznačný – když brána pošle stejný
-- záznam znovu (např. po výpadku Wi-Fi), INSERT OR IGNORE ho přeskočí.
CREATE TABLE IF NOT EXISTS passages (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    gate        TEXT    NOT NULL,           -- "START" / "FINISH" / …
    session     TEXT    NOT NULL,           -- náhodné ID relace brány (mění se po restartu ESP32)
    seq         INTEGER NOT NULL,           -- pořadové číslo průchodu v relaci
    runner_id   TEXT    NOT NULL,           -- ID závodníka (ASCII z EPC, např. "UNI004")
    epc         TEXT    NOT NULL,           -- celé EPC hexadecimálně
    time_ms     INTEGER NOT NULL,           -- čas průchodu (max RSSI), ms od startu ESP32
    first_ms    INTEGER NOT NULL,
    last_ms     INTEGER NOT NULL,
    rssi_max    INTEGER NOT NULL,
    reads       INTEGER NOT NULL,
    sent_ms     INTEGER,                    -- millis() ESP32 v okamžiku odeslání
    received_at INTEGER NOT NULL,           -- čas přijetí serverem (Unix ms)
    time_est    INTEGER,                    -- odhad skutečného času průchodu (Unix ms)
    sync        TEXT,                       -- ID synchronizace času bran (ESP-NOW); stejné
                                            -- sync = time_ms ve společné časové základně
    UNIQUE (gate, session, seq)
);
CREATE INDEX IF NOT EXISTS idx_passages_runner ON passages (runner_id);

-- Registrace závodníků – přiřazení jména ke startovnímu číslu (ID čipu).
CREATE TABLE IF NOT EXISTS runners (
    runner_id TEXT PRIMARY KEY,
    name      TEXT NOT NULL DEFAULT '',
    category  TEXT NOT NULL DEFAULT ''
);
"""


def connect(path: str) -> sqlite3.Connection:
    conn = sqlite3.connect(path, timeout=10)
    conn.row_factory = sqlite3.Row
    conn.execute("PRAGMA journal_mode=WAL")
    conn.execute("PRAGMA foreign_keys=ON")
    return conn


def init(path: str) -> None:
    with closing(connect(path)) as conn:
        conn.executescript(SCHEMA)
        migrate(conn)


def migrate(conn: sqlite3.Connection) -> None:
    """Doplní sloupce, které ve starší databázi chybí (data zůstanou)."""
    cols = {r["name"] for r in conn.execute("PRAGMA table_info(passages)")}
    if "sync" not in cols:
        conn.execute("ALTER TABLE passages ADD COLUMN sync TEXT")
        conn.commit()
