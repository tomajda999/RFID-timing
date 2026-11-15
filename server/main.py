"""Server časomíry – přijímá průchody z bran (ESP32) a zobrazuje výsledky.

Spuštění (ze složky server/):
    uvicorn main:app --host 0.0.0.0 --port 8000

Konfigurace proměnnými prostředí:
    CASOMIRA_DB       cesta k databázi (výchozí casomira.db)
    CASOMIRA_API_KEY  když je nastavený, brány ho musí posílat v hlavičce X-Api-Key
"""

import os
import time
from contextlib import asynccontextmanager, closing
from pathlib import Path
from typing import Annotated, Optional, Union

from fastapi import Depends, FastAPI, Header, HTTPException, Query
from fastapi.responses import FileResponse
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel, Field

import db

STATIC_DIR = Path(__file__).parent / "static"
UINT32 = 2**32
MAX_BATCH = 50


# ------------------------------------------------------------------ modely

class PassageIn(BaseModel):
    """Průchod tak, jak ho posílá ESP32 (passageToJson v Passage.cpp)."""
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


class RunnerIn(BaseModel):
    name: str = Field(default="", max_length=100)
    category: str = Field(default="", max_length=50)


# ------------------------------------------------------------------ aplikace

def create_app(db_path: Optional[str] = None, api_key: Optional[str] = None) -> FastAPI:
    db_path = db_path or os.environ.get("CASOMIRA_DB", "casomira.db")
    api_key = api_key if api_key is not None else os.environ.get("CASOMIRA_API_KEY", "")

    @asynccontextmanager
    async def lifespan(_app: FastAPI):
        db.init(db_path)
        yield

    app = FastAPI(title="Časomíra", lifespan=lifespan)

    def get_db():
        with closing(db.connect(db_path)) as conn:
            yield conn

    def check_api_key(x_api_key: Annotated[Optional[str], Header()] = None):
        if api_key and x_api_key != api_key:
            raise HTTPException(status_code=401, detail="Neplatný API klíč")

    DB = Annotated[object, Depends(get_db)]

    # ---------------------------------------------------------- příjem dat

    @app.post("/api/passages", dependencies=[Depends(check_api_key)])
    def post_passages(body: Union[PassageIn, list[PassageIn]], conn: DB):
        """Přijme jeden průchod nebo dávku (pole) průchodů z brány.

        Odpověď 200 znamená, že jsou data bezpečně v databázi – teprve pak
        je brána smí odstranit ze své fronty. Duplicitní záznamy (stejné
        gate+session+seq) se tiše přeskočí, takže opakované odeslání nevadí.
        """
        items = body if isinstance(body, list) else [body]
        if len(items) > MAX_BATCH:
            raise HTTPException(status_code=413, detail=f"Max. {MAX_BATCH} průchodů v dávce")

        received = int(time.time() * 1000)
        inserted = 0
        with conn:  # jedna transakce pro celou dávku
            for p in items:
                cur = conn.execute(
                    """INSERT OR IGNORE INTO passages
                       (gate, session, seq, runner_id, epc, time_ms, first_ms, last_ms,
                        rssi_max, reads, sent_ms, received_at, time_est, sync)
                       VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?)""",
                    (p.gate.upper(), p.session.upper(), p.seq, p.id, p.epc.upper(),
                     p.time_ms, p.first_ms, p.last_ms, p.rssi_max, p.reads,
                     p.sent_ms, received, estimate_time(p, received),
                     p.sync.upper() if p.sync else None),
                )
                inserted += cur.rowcount
        return {"inserted": inserted, "duplicates": len(items) - inserted}

    # ---------------------------------------------------------- čtení dat

    @app.get("/api/passages")
    def get_passages(conn: DB,
                     after_id: int = 0,
                     gate: Optional[str] = None,
                     limit: int = Query(default=500, ge=1, le=5000)):
        """Průchody s id > after_id (webové rozhraní si tak stahuje jen nové)."""
        sql = """SELECT p.*, COALESCE(r.name, '') AS name, COALESCE(r.category, '') AS category
                 FROM passages p LEFT JOIN runners r ON r.runner_id = p.runner_id
                 WHERE p.id > ?"""
        args: list = [after_id]
        if gate:
            sql += " AND p.gate = ?"
            args.append(gate.upper())
        sql += " ORDER BY p.id LIMIT ?"
        args.append(limit)
        return [dict(r) for r in conn.execute(sql, args)]

    @app.get("/api/status")
    def get_status(conn: DB):
        """Stav bran – kdy se naposledy ozvaly a kolik průchodů poslaly."""
        gates = conn.execute(
            """SELECT gate, COUNT(*) AS passages, MAX(received_at) AS last_received,
                      (SELECT session FROM passages p2 WHERE p2.gate = p.gate
                       ORDER BY received_at DESC, id DESC LIMIT 1) AS session,
                      (SELECT sync FROM passages p3 WHERE p3.gate = p.gate
                       ORDER BY received_at DESC, id DESC LIMIT 1) AS sync
               FROM passages p GROUP BY gate ORDER BY gate"""
        ).fetchall()
        return {"server_time": int(time.time() * 1000), "gates": [dict(g) for g in gates]}

    @app.get("/api/results")
    def get_results(conn: DB):
        return compute_results(conn)

    # ---------------------------------------------------------- závodníci

    @app.get("/api/runners")
    def get_runners(conn: DB):
        return [dict(r) for r in conn.execute("SELECT * FROM runners ORDER BY runner_id")]

    @app.put("/api/runners/{runner_id}")
    def put_runner(runner_id: str, runner: RunnerIn, conn: DB):
        if not runner_id or len(runner_id) > 32:
            raise HTTPException(status_code=422, detail="Neplatné ID závodníka")
        with conn:
            conn.execute(
                """INSERT INTO runners (runner_id, name, category) VALUES (?,?,?)
                   ON CONFLICT(runner_id) DO UPDATE SET name=excluded.name,
                                                        category=excluded.category""",
                (runner_id, runner.name, runner.category),
            )
        return {"runner_id": runner_id, **runner.model_dump()}

    @app.delete("/api/runners/{runner_id}")
    def delete_runner(runner_id: str, conn: DB):
        with conn:
            conn.execute("DELETE FROM runners WHERE runner_id = ?", (runner_id,))
        return {"deleted": runner_id}

    # ---------------------------------------------------------- web

    @app.get("/")
    def index():
        return FileResponse(STATIC_DIR / "index.html")

    app.mount("/static", StaticFiles(directory=STATIC_DIR), name="static")
    return app


# ------------------------------------------------------------------ výpočty

def estimate_time(p: PassageIn, received_ms: int) -> Optional[int]:
    """Odhad skutečného času průchodu (Unix ms).

    Brána zná jen millis() od svého startu. Když ale pošle i sent_ms (svůj
    millis() v okamžiku odeslání), víme, že průchod nastal (sent_ms - time_ms)
    ms před přijetím na serveru. Chyba odhadu = doba přenosu po síti
    (v lokální síti jednotky až desítky ms). Funguje i pro záznamy, které
    čekaly ve frontě během výpadku Wi-Fi, dokud se ESP32 nerestartuje.
    Modulo 2^32 ošetřuje přetečení millis() po 49 dnech.
    """
    if p.sent_ms is None:
        return None
    age = (p.sent_ms - p.time_ms) % UINT32
    return received_ms - age


def race_time(start, finish) -> tuple[int, bool]:
    """Čas závodníka v ms a zda je spočítaný ze synchronizovaných hodin bran."""
    if start["sync"] and start["sync"] == finish["sync"]:
        diff = (finish["time_ms"] - start["time_ms"]) % UINT32  # přetečení millis()
        if diff < UINT32 // 2:                                  # záporný rozdíl = nesmysl
            return diff, True
    return finish["time_est"] - start["time_est"], False


def compute_results(conn) -> list[dict]:
    """Výsledky: čas = první průchod cílem po startu − poslední průchod startem.

    Když mají průchod startem i cílem stejné sync (brány se před závodem
    synchronizovaly přes ESP-NOW), počítá se čas přímo z hodin bran:
    time_ms(cíl) − time_ms(start). Je to přesné na jednotky ms a nezávisí na
    Wi-Fi ani hodinách serveru. Jinak se použije odhad z času přijetí (time_est).

    Když závodník nemá průchod startem, je ve výsledcích bez času
    (status "bez startu"), stejně tak bez průchodu cílem ("na trati").
    """
    rows = conn.execute(
        """SELECT runner_id, gate, time_est, time_ms, sync FROM passages
           WHERE time_est IS NOT NULL AND gate IN ('START', 'FINISH')
           ORDER BY time_est"""
    ).fetchall()
    runners = {r["runner_id"]: dict(r) for r in conn.execute("SELECT * FROM runners")}

    data: dict[str, dict] = {}
    for r in rows:
        d = data.setdefault(r["runner_id"], {"start": None, "finish": None})
        if r["gate"] == "START":
            if d["finish"] is None:
                d["start"] = r       # poslední průchod startem před cílem
        elif d["start"] is not None and d["finish"] is None:
            d["finish"] = r          # první průchod cílem po startu
        elif d["start"] is None and d["finish"] is None:
            d["finish_no_start"] = r

    results = []
    for runner_id, d in data.items():
        info = runners.get(runner_id, {})
        start, finish = d["start"], d["finish"]
        total, synced = None, False
        if start is not None and finish is not None:
            total, synced = race_time(start, finish)
        if total is not None:
            status = "dokončil"
        elif d["start"] is not None:
            status = "na trati"
        else:
            status = "bez startu"
        results.append({
            "runner_id": runner_id,
            "name": info.get("name", ""),
            "category": info.get("category", ""),
            "start": start["time_est"] if start is not None else None,
            "finish": (finish or d.get("finish_no_start") or {"time_est": None})["time_est"],
            "total_ms": total,
            "synced": synced,
            "status": status,
        })

    # dokončení podle času, pak na trati, pak bez startu
    order = {"dokončil": 0, "na trati": 1, "bez startu": 2}
    results.sort(key=lambda x: (order[x["status"]], x["total_ms"] or 0, x["runner_id"]))
    rank = 0
    for r in results:
        if r["status"] == "dokončil":
            rank += 1
            r["rank"] = rank
        else:
            r["rank"] = None
    return results


app = create_app()
