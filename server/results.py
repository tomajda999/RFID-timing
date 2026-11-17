"""Výpočet výsledků závodu – po sekcích a celkem.

Sekce = měřený úsek: průjezd branou start_gate a pak finish_gate, oba
v časovém okně sekce. Závod bez definovaných sekcí má jednu výchozí sekci
START -> FINISH bez časového okna.

Čas v sekci = první průjezd cílem sekce po startu − poslední průjezd startem
sekce před ním. Celkový čas = součet časů všech sekcí; v celkovém pořadí
jsou jen závodníci, kteří dokončili všechny sekce.
"""

from typing import Optional

UINT32 = 2**32
DEFAULT_SECTION = {"id": None, "name": "Závod", "position": 0, "start_gate": "START",
                   "finish_gate": "FINISH", "starts_at": None, "ends_at": None}

STATUS_ORDER = {"dokončil": 0, "na trati": 1, "bez startu": 2}


def race_time(start, finish) -> tuple[int, bool]:
    """Čas mezi průjezdy v ms a zda je spočítaný ze synchronizovaných hodin bran.

    Mají-li oba průjezdy stejné sync (brány synchronizované přes ESP-NOW),
    počítá se přímo z hodin bran: time_ms(cíl) − time_ms(start). Jinak
    z odhadu skutečného času (time_est).
    """
    if start["sync"] and start["sync"] == finish["sync"]:
        diff = (finish["time_ms"] - start["time_ms"]) % UINT32  # přetečení millis()
        if diff < UINT32 // 2:                                  # záporný rozdíl = nesmysl
            return diff, True
    return finish["time_est"] - start["time_est"], False


def section_results(rows, section: dict) -> dict[str, dict]:
    """Výsledky jedné sekce: {runner_id: {...}}. rows = průjezdy závodu seřazené
    podle time_est (jen platné, s time_est)."""
    sg, fg = section["start_gate"], section["finish_gate"]
    t0, t1 = section["starts_at"], section["ends_at"]

    data: dict[str, dict] = {}
    for r in rows:
        if r["gate"] not in (sg, fg):
            continue
        if (t0 is not None and r["time_est"] < t0) or (t1 is not None and r["time_est"] > t1):
            continue
        d = data.setdefault(r["runner_id"], {"start": None, "finish": None, "orphan": None})
        if d["finish"] is not None:
            continue                        # sekce dokončena, další průjezdy nehrají roli
        if sg == fg:
            # okruh s jednou bránou: 1. průjezd = start, 2. průjezd = cíl
            if d["start"] is None:
                d["start"] = r
            else:
                d["finish"] = r
        elif r["gate"] == sg:
            d["start"] = r                  # poslední průjezd startem před cílem
        elif d["start"] is not None:
            d["finish"] = r                 # první průjezd cílem po startu
        elif d["orphan"] is None:
            d["orphan"] = r                 # cíl bez startu

    out = {}
    for runner_id, d in data.items():
        start, finish = d["start"], d["finish"]
        total, synced = (None, False)
        if start is not None and finish is not None:
            total, synced = race_time(start, finish)
            status = "dokončil"
        elif start is not None:
            status = "na trati"
        else:
            status = "bez startu"
        out[runner_id] = {
            "start": start["time_est"] if start is not None else None,
            "finish": (finish or d["orphan"])["time_est"] if (finish or d["orphan"]) else None,
            "total_ms": total,
            "synced": synced,
            "status": status,
        }
    return out


def rank(rows: list[dict]) -> list[dict]:
    rows.sort(key=lambda x: (STATUS_ORDER[x["status"]], x["total_ms"] or 0, x["runner_id"]))
    n = 0
    for r in rows:
        if r["status"] == "dokončil":
            n += 1
            r["rank"] = n
        else:
            r["rank"] = None
    return rows


def compute_race_results(conn, race_id: int) -> dict:
    """Výsledky závodu: {"sections": [...], "overall": [...]}"""
    sections = [dict(s) for s in conn.execute(
        "SELECT * FROM sections WHERE race_id = ? ORDER BY position, id", (race_id,))]
    if not sections:
        sections = [dict(DEFAULT_SECTION)]

    rows = conn.execute(
        """SELECT runner_id, gate, time_est, time_ms, sync FROM passages
           WHERE race_id = ? AND deleted_at IS NULL AND time_est IS NOT NULL
           ORDER BY time_est, id""", (race_id,)).fetchall()
    runners = {r["runner_id"]: dict(r) for r in conn.execute(
        "SELECT runner_id, name, category FROM runners WHERE race_id = ?", (race_id,))}

    def info(runner_id):
        r = runners.get(runner_id, {})
        return {"runner_id": runner_id, "name": r.get("name", ""), "category": r.get("category", "")}

    per_section = []
    for s in sections:
        res = section_results(rows, s)
        per_section.append((s, res))

    # --- celkové výsledky: součet sekcí
    ids = sorted({rid for _, res in per_section for rid in res})
    overall = []
    for rid in ids:
        parts = [res.get(rid) for _, res in per_section]
        done = [p for p in parts if p and p["status"] == "dokončil"]
        started = [p for p in parts if p and p["status"] != "bez startu"]
        if len(done) == len(parts):
            status, total = "dokončil", sum(p["total_ms"] for p in done)
        elif started:
            status, total = "na trati", None     # aspoň jedna sekce rozjetá
        else:
            status, total = "bez startu", None
        first = next((p for p in parts if p), None)
        last = parts[-1]
        overall.append({
            **info(rid),
            "start": first["start"] if first else None,
            "finish": last["finish"] if last else None,
            "total_ms": total,
            "synced": status == "dokončil" and all(p["synced"] for p in done),
            "status": status,
            "sections": [{"section_id": s["id"], "total_ms": p["total_ms"] if p else None,
                          "status": p["status"] if p else None}
                         for (s, _), p in zip(per_section, parts)],
        })

    return {
        "sections": [
            {"id": s["id"], "name": s["name"], "start_gate": s["start_gate"],
             "finish_gate": s["finish_gate"], "starts_at": s["starts_at"], "ends_at": s["ends_at"],
             "results": rank([{**info(rid), **r} for rid, r in res.items()])}
            for s, res in per_section
        ],
        "overall": rank(overall),
    }
