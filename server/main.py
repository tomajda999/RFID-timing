"""Server časomíry – přijímá průjezdy z bran (ESP32) a zobrazuje výsledky.

Spuštění (ze složky server/):
    uvicorn main:app --host 0.0.0.0 --port 8000

Konfigurace proměnnými prostředí:
    CASOMIRA_DB              cesta k databázi (výchozí casomira.db)
    CASOMIRA_API_KEY         když je nastavený, brány ho musí posílat v hlavičce X-Api-Key
    CASOMIRA_ADMIN_PASSWORD  heslo administrace (bez něj je administrace vypnutá)

Veřejná část (bez přihlášení): příjem dat z bran, výsledky, stav bran.
Průjezdy vidí jen přihlášený administrátor.
Administrace (/admin, API /api/admin/…): viz admin.py.
"""

import os
import time
from contextlib import asynccontextmanager
from pathlib import Path
from typing import Annotated, Optional, Union

from fastapi import Depends, FastAPI, Header, HTTPException, Query, Request
from fastapi.responses import FileResponse
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel, Field

import admin
import db
from deps import DB
from results import UINT32, compute_race_results

STATIC_DIR = Path(__file__).parent / "static"
MAX_BATCH = 50


# ------------------------------------------------------------------ modely

class PassageIn(BaseModel):
    """Průjezd tak, jak ho posílá ESP32 (passageToJson v Passage.cpp)."""
    gate: str = Field(min_length=1, max_length=16, pattern=r"^[A-Za-z0-9_-]+$")
    session: str = Field(min_length=1, max_length=16, pattern=r"^[0-9A-Fa-f]+$")
    seq: int = Field(ge=1, lt=UINT32)
    id: str = Field(max_length=32)
    epc: str = Field(max_length=128, pattern=r"^[0-9A-Fa-f]*$")
    time_ms: int = Field(ge=0, lt=UINT32)
    first_ms: int = Field(ge=0, lt=UINT32)
    last_ms: int = Field(ge=0, lt=UINT32)
    rssi_max: int = Field(ge=-128, le=127)
    reads: int = Field(ge=0, le=65535)
    sent_ms: Optional[int] = Field(default=None, ge=0, lt=UINT32)
    sync: Optional[str] = Field(default=None, max_length=16, pattern=r"^[0-9A-Fa-f]*$")


# ------------------------------------------------------------------ aplikace

def create_app(db_path: Optional[str] = None, api_key: Optional[str] = None,
               admin_password: Optional[str] = None) -> FastAPI:
    db_path = db_path or os.environ.get("CASOMIRA_DB", "casomira.db")
    api_key = api_key if api_key is not None else os.environ.get("CASOMIRA_API_KEY", "")
    if admin_password is None:
        admin_password = os.environ.get("CASOMIRA_ADMIN_PASSWORD", "")

    @asynccontextmanager
    async def lifespan(_app: FastAPI):
        db.init(db_path)
        yield

    app = FastAPI(title="Časomíra", lifespan=lifespan)
    app.state.db_path = db_path
    app.state.admin_password = admin_password
    app.include_router(admin.auth)
    app.include_router(admin.router)

    def check_api_key(x_api_key: Annotated[Optional[str], Header()] = None):
        if api_key and x_api_key != api_key:
            raise HTTPException(status_code=401, detail="Neplatný API klíč")

    def race_or_active(conn, race_id: Optional[int]) -> int:
        if race_id is None:
            return db.active_race_id(conn)
        if not conn.execute("SELECT 1 FROM races WHERE id = ?", (race_id,)).fetchone():
            raise HTTPException(status_code=404, detail="Závod neexistuje")
        return race_id

    # ---------------------------------------------------------- příjem dat z bran

    @app.post("/api/passages", dependencies=[Depends(check_api_key)])
    def post_passages(body: Union[PassageIn, list[PassageIn]], conn: DB):
        """Přijme jeden průjezd nebo dávku (pole) průjezdů z brány.

        Průjezdy se uloží do aktivního závodu. Odpověď 200 znamená, že jsou
        data bezpečně v databázi – teprve pak je brána smí odstranit ze své
        fronty. Duplicitní záznamy (stejné gate+session+seq) se tiše
        přeskočí, takže opakované odeslání nevadí.
        """
        items = body if isinstance(body, list) else [body]
        if len(items) > MAX_BATCH:
            raise HTTPException(status_code=413, detail=f"Max. {MAX_BATCH} průjezdů v dávce")

        received = db.now_ms()
        inserted = 0
        with conn:  # jedna transakce pro celou dávku
            race_id = db.active_race_id(conn)
            for p in items:
                cur = conn.execute(
                    """INSERT OR IGNORE INTO passages
                       (gate, session, seq, runner_id, epc, time_ms, first_ms, last_ms,
                        rssi_max, reads, sent_ms, received_at, time_est, sync, race_id)
                       VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)""",
                    (p.gate.upper(), p.session.upper(), p.seq, p.id, p.epc.upper(),
                     p.time_ms, p.first_ms, p.last_ms, p.rssi_max, p.reads,
                     p.sent_ms, received, estimate_time(p, received),
                     p.sync.upper() if p.sync else None, race_id),
                )
                inserted += cur.rowcount
        return {"inserted": inserted, "duplicates": len(items) - inserted}

    # ---------------------------------------------------------- veřejné čtení (výsledky)

    @app.get("/api/races")
    def get_races(conn: DB):
        return [dict(r) for r in conn.execute(
            """SELECT r.*, (SELECT COUNT(*) FROM passages p
                            WHERE p.race_id = r.id AND p.deleted_at IS NULL) AS passages,
                           (SELECT COUNT(*) FROM sections s WHERE s.race_id = r.id) AS sections
               FROM races r ORDER BY r.id DESC""")]

    @app.get("/api/races/{race_id}/sections")
    def get_sections(race_id: int, conn: DB):
        race_or_active(conn, race_id)
        return [dict(s) for s in conn.execute(
            "SELECT * FROM sections WHERE race_id = ? ORDER BY position, id", (race_id,))]

    @app.get("/api/races/{race_id}/runners")
    def get_race_runners(race_id: int, conn: DB):
        race_or_active(conn, race_id)
        return [dict(r) for r in conn.execute(
            "SELECT * FROM runners WHERE race_id = ? ORDER BY runner_id", (race_id,))]

    @app.get("/api/races/{race_id}/results")
    def get_race_results(race_id: int, conn: DB):
        race_or_active(conn, race_id)
        race = dict(conn.execute("SELECT * FROM races WHERE id = ?", (race_id,)).fetchone())
        return {"race": race, **compute_race_results(conn, race_id)}

    @app.get("/api/passages", dependencies=[Depends(admin.require_admin)])
    def get_passages(conn: DB,
                     race_id: Optional[int] = None,
                     after_id: int = 0,
                     gate: Optional[str] = None,
                     limit: int = Query(default=500, ge=1, le=5000)):
        """Platné průjezdy závodu (výchozí aktivní) s id > after_id.
        Jen pro přihlášeného administrátora – veřejně se průjezdy nezobrazují."""
        race_id = race_or_active(conn, race_id)
        sql = """SELECT p.*, COALESCE(r.name, '') AS name, COALESCE(r.category, '') AS category
                 FROM passages p
                 LEFT JOIN runners r ON r.race_id = p.race_id AND r.runner_id = p.runner_id
                 WHERE p.race_id = ? AND p.deleted_at IS NULL AND p.id > ?"""
        args: list = [race_id, after_id]
        if gate:
            sql += " AND p.gate = ?"
            args.append(gate.upper())
        sql += " ORDER BY p.id LIMIT ?"
        args.append(limit)
        return [dict(r) for r in conn.execute(sql, args)]

    @app.get("/api/status")
    def get_status(conn: DB):
        """Aktivní závod a stav bran – kdy se naposledy ozvaly a kolik průjezdů
        poslaly. admin_version se mění s každou úpravou v administraci."""
        race_id = db.active_race_id(conn)
        gates = conn.execute(
            """SELECT gate, COUNT(*) AS passages, MAX(received_at) AS last_received,
                      (SELECT session FROM passages p2 WHERE p2.gate = p.gate AND p2.race_id = p.race_id
                       ORDER BY received_at DESC, id DESC LIMIT 1) AS session,
                      (SELECT sync FROM passages p3 WHERE p3.gate = p.gate AND p3.race_id = p.race_id
                       ORDER BY received_at DESC, id DESC LIMIT 1) AS sync
               FROM passages p WHERE p.race_id = ? AND p.deleted_at IS NULL
               GROUP BY gate ORDER BY gate""", (race_id,)).fetchall()
        race = dict(conn.execute("SELECT * FROM races WHERE id = ?", (race_id,)).fetchone())
        return {"server_time": db.now_ms(), "active_race": race,
                "admin_version": db.admin_version(conn), "gates": [dict(g) for g in gates]}

    # --- kompatibilita se starší verzí (aktivní závod)

    @app.get("/api/results")
    def get_results(conn: DB):
        """Celkové výsledky aktivního závodu."""
        return compute_race_results(conn, db.active_race_id(conn))["overall"]

    @app.get("/api/runners")
    def get_runners(conn: DB):
        return get_race_runners(db.active_race_id(conn), conn)

    # ---------------------------------------------------------- web

    @app.get("/")
    def index():
        return FileResponse(STATIC_DIR / "index.html")

    @app.get("/admin")
    def admin_page():
        return FileResponse(STATIC_DIR / "admin.html")

    app.mount("/static", StaticFiles(directory=STATIC_DIR), name="static")
    return app


# ------------------------------------------------------------------ výpočty

def estimate_time(p: PassageIn, received_ms: int) -> Optional[int]:
    """Odhad skutečného času průjezdu (Unix ms).

    Brána zná jen millis() od svého startu. Když ale pošle i sent_ms (svůj
    millis() v okamžiku odeslání), víme, že průjezd nastal (sent_ms - time_ms)
    ms před přijetím na serveru. Chyba odhadu = doba přenosu po síti
    (v lokální síti jednotky až desítky ms). Funguje i pro záznamy, které
    čekaly ve frontě během výpadku Wi-Fi, dokud se ESP32 nerestartuje.
    Modulo 2^32 ošetřuje přetečení millis() po 49 dnech.
    """
    if p.sent_ms is None:
        return None
    age = (p.sent_ms - p.time_ms) % UINT32
    return received_ms - age


app = create_app()
