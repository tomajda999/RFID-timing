"""Databáze časomíry (SQLite).

SQLite je jeden soubor, nepotřebuje žádný databázový server a pro desítky
až stovky zápisů za minutu bohatě stačí. Režim WAL dovolí číst (webové
rozhraní) a zároveň zapisovat (brány) bez vzájemného blokování.

Struktura:
    races      závody; právě jeden je aktivní – do něj se ukládají nové průjezdy
    sections   sekce (měřené úseky) závodu: brána startu, brána cíle, časové okno
    passages   průjezdy z bran (race_id = závod, deleted_at = smazáno administrátorem)
    runners    závodníci přihlášení do závodu (ID čipu -> jméno, kategorie)
    admin_sessions  přihlášení administrátora
"""

import sqlite3
import time
from contextlib import closing

SCHEMA = """
CREATE TABLE IF NOT EXISTS races (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    name        TEXT    NOT NULL,
    date        TEXT    NOT NULL DEFAULT '',      -- datum závodu (YYYY-MM-DD), jen informativně
    note        TEXT    NOT NULL DEFAULT '',
    active      INTEGER NOT NULL DEFAULT 0,       -- 1 = sem se ukládají nové průjezdy
    created_at  INTEGER NOT NULL
);

-- Sekce = měřený úsek závodu. Průjezd patří do sekce, když prošel bránou
-- start_gate / finish_gate a jeho čas (time_est) je v okně starts_at–ends_at
-- (NULL = bez omezení). Okno odliší sekce, které používají stejné brány
-- (např. jedna dvojice bran přenášená mezi etapami).
CREATE TABLE IF NOT EXISTS sections (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    race_id     INTEGER NOT NULL REFERENCES races(id) ON DELETE CASCADE,
    name        TEXT    NOT NULL,
    position    INTEGER NOT NULL DEFAULT 0,       -- pořadí sekcí v závodě
    start_gate  TEXT    NOT NULL DEFAULT 'START',
    finish_gate TEXT    NOT NULL DEFAULT 'FINISH',
    starts_at   INTEGER,                          -- Unix ms, NULL = od začátku
    ends_at     INTEGER                           -- Unix ms, NULL = do konce
);

-- Jeden řádek = jeden průjezd závodníka jednou bránou (data z ESP32).
-- Klíč (gate, session, seq) je jednoznačný – když brána pošle stejný
-- záznam znovu (např. po výpadku Wi-Fi), INSERT OR IGNORE ho přeskočí.
-- Smazání administrátorem jen nastaví deleted_at (záznam zůstane, aby ho
-- brána nemohla poslat znovu a aby šel obnovit).
CREATE TABLE IF NOT EXISTS passages (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    gate        TEXT    NOT NULL,           -- "START" / "FINISH" / …
    session     TEXT    NOT NULL,           -- náhodné ID relace brány (mění se po restartu ESP32)
    seq         INTEGER NOT NULL,           -- pořadové číslo průjezdu v relaci
    runner_id   TEXT    NOT NULL,           -- ID závodníka (ASCII z EPC, např. "UNI004")
    epc         TEXT    NOT NULL,           -- celé EPC hexadecimálně
    time_ms     INTEGER NOT NULL,           -- čas průjezdu (max RSSI), ms podle hodin brány
    first_ms    INTEGER NOT NULL,
    last_ms     INTEGER NOT NULL,
    rssi_max    INTEGER NOT NULL,
    reads       INTEGER NOT NULL,
    sent_ms     INTEGER,                    -- millis() ESP32 v okamžiku odeslání
    received_at INTEGER NOT NULL,           -- čas přijetí serverem (Unix ms)
    time_est    INTEGER,                    -- odhad skutečného času průjezdu (Unix ms)
    sync        TEXT,                       -- ID synchronizace času bran (ESP-NOW); stejné
                                            -- sync = time_ms ve společné časové základně
    race_id     INTEGER REFERENCES races(id) ON DELETE CASCADE,
    deleted_at  INTEGER,                    -- Unix ms smazání, NULL = platný
    UNIQUE (gate, session, seq)
);
CREATE INDEX IF NOT EXISTS idx_passages_runner ON passages (runner_id);

-- Závodníci přihlášení do závodu – přiřazení jména ke startovnímu číslu (ID čipu).
CREATE TABLE IF NOT EXISTS runners (
    race_id   INTEGER NOT NULL REFERENCES races(id) ON DELETE CASCADE,
    runner_id TEXT    NOT NULL,
    name      TEXT    NOT NULL DEFAULT '',
    category  TEXT    NOT NULL DEFAULT '',
    PRIMARY KEY (race_id, runner_id)
);

-- Počítadlo změn provedených administrátorem (mazání, přesuny…) – webové
-- rozhraní podle něj pozná, že má data načíst znovu celá.
CREATE TABLE IF NOT EXISTS meta (
    key   TEXT    PRIMARY KEY,
    value INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS admin_sessions (
    token_hash TEXT    PRIMARY KEY,         -- SHA-256 tokenu z cookie (token sám se neukládá)
    created_at INTEGER NOT NULL,
    expires_at INTEGER NOT NULL
);
"""


def now_ms() -> int:
    return int(time.time() * 1000)


def connect(path: str) -> sqlite3.Connection:
    # check_same_thread=False: FastAPI otevře připojení (závislost get_db)
    # v jiném vlákně threadpoolu, než ve kterém pak běží obsluha požadavku.
    # Každý požadavek má vlastní připojení a používá ho postupně, sdílené
    # mezi požadavky není – je to tedy bezpečné.
    conn = sqlite3.connect(path, timeout=10, check_same_thread=False)
    conn.row_factory = sqlite3.Row
    conn.execute("PRAGMA journal_mode=WAL")
    conn.execute("PRAGMA foreign_keys=ON")
    return conn


def init(path: str) -> None:
    with closing(connect(path)) as conn:
        conn.executescript(SCHEMA)
        migrate(conn)
        ensure_active_race(conn)


def migrate(conn: sqlite3.Connection) -> None:
    """Převede databázi ze starší verze na aktuální (data zůstanou)."""
    cols = {r["name"] for r in conn.execute("PRAGMA table_info(passages)")}
    with conn:
        if "sync" not in cols:
            conn.execute("ALTER TABLE passages ADD COLUMN sync TEXT")
        if "race_id" not in cols:
            conn.execute("ALTER TABLE passages ADD COLUMN race_id INTEGER "
                         "REFERENCES races(id) ON DELETE CASCADE")
        if "deleted_at" not in cols:
            conn.execute("ALTER TABLE passages ADD COLUMN deleted_at INTEGER")
        conn.execute("CREATE INDEX IF NOT EXISTS idx_passages_race ON passages (race_id, id)")

        # starší tabulka runners neměla race_id – převést do aktuálního tvaru
        rcols = {r["name"] for r in conn.execute("PRAGMA table_info(runners)")}
        if "race_id" not in rcols:
            race_id = ensure_active_race(conn)
            conn.execute("ALTER TABLE runners RENAME TO runners_old")
            conn.execute("""CREATE TABLE runners (
                race_id   INTEGER NOT NULL REFERENCES races(id) ON DELETE CASCADE,
                runner_id TEXT    NOT NULL,
                name      TEXT    NOT NULL DEFAULT '',
                category  TEXT    NOT NULL DEFAULT '',
                PRIMARY KEY (race_id, runner_id))""")
            conn.execute("""INSERT INTO runners (race_id, runner_id, name, category)
                            SELECT ?, runner_id, name, category FROM runners_old""", (race_id,))
            conn.execute("DROP TABLE runners_old")

        # průjezdy ze starší verze (bez závodu) patří do aktivního závodu
        if conn.execute("SELECT 1 FROM passages WHERE race_id IS NULL LIMIT 1").fetchone():
            race_id = ensure_active_race(conn)
            conn.execute("UPDATE passages SET race_id = ? WHERE race_id IS NULL", (race_id,))


def ensure_active_race(conn: sqlite3.Connection) -> int:
    """Vrátí ID aktivního závodu; když žádný není, aktivuje/vytvoří ho."""
    row = conn.execute("SELECT id FROM races WHERE active = 1 LIMIT 1").fetchone()
    if row:
        return row["id"]
    row = conn.execute("SELECT id FROM races ORDER BY id DESC LIMIT 1").fetchone()
    with conn:
        if row:
            race_id = row["id"]
        else:
            race_id = conn.execute("INSERT INTO races (name, created_at) VALUES (?, ?)",
                                   ("Závod 1", now_ms())).lastrowid
        conn.execute("UPDATE races SET active = (id = ?)", (race_id,))
    return race_id


def bump_version(conn: sqlite3.Connection) -> None:
    """Zvýší počítadlo změn (volat v transakci po každé úpravě dat administrátorem)."""
    conn.execute("""INSERT INTO meta (key, value) VALUES ('admin_version', 1)
                    ON CONFLICT(key) DO UPDATE SET value = value + 1""")


def admin_version(conn: sqlite3.Connection) -> int:
    row = conn.execute("SELECT value FROM meta WHERE key = 'admin_version'").fetchone()
    return row["value"] if row else 0


def active_race_id(conn: sqlite3.Connection) -> int:
    row = conn.execute("SELECT id FROM races WHERE active = 1 LIMIT 1").fetchone()
    return row["id"] if row else ensure_active_race(conn)
