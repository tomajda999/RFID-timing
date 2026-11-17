"""Testy administrace: přihlášení, závody, sekce, mazání průjezdů, závodníci."""
import sqlite3
import sys
import time
from pathlib import Path

import pytest
from fastapi.testclient import TestClient

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from main import create_app  # noqa: E402

PW = "tajne-heslo"


def passage(gate="FINISH", seq=1, rid="UNI001", time_ms=10000, sent_ms=None, session="A1", sync=""):
    return {"gate": gate, "session": session, "seq": seq, "id": rid, "epc": "00",
            "time_ms": time_ms, "first_ms": time_ms, "last_ms": time_ms, "rssi_max": -50,
            "reads": 5, "sent_ms": sent_ms if sent_ms is not None else time_ms, "sync": sync}


@pytest.fixture
def client(tmp_path):
    with TestClient(create_app(db_path=str(tmp_path / "t.db"), api_key="", admin_password=PW)) as c:
        yield c


@pytest.fixture
def admin(client):
    assert client.post("/api/admin/login", json={"password": PW}).status_code == 200
    return client


def active(c):
    return c.get("/api/status").json()["active_race"]["id"]


# ------------------------------------------------------------------ přihlášení

def test_admin_requires_login(client):
    assert client.get("/api/admin/me").status_code == 401
    assert client.get("/api/passages").status_code == 401        # průjezdy nejsou veřejné
    assert client.get("/api/admin/passages").status_code == 401
    assert client.post("/api/passages", json=passage()).status_code == 200   # brány posílat můžou
    assert client.get("/api/results").status_code == 200         # výsledky veřejné jsou
    assert client.post("/api/admin/races", json={"name": "X"}).status_code == 401
    assert client.post("/api/admin/passages/delete", json={"ids": [1]}).status_code == 401


def test_login_wrong_password(client, monkeypatch):
    monkeypatch.setattr(time, "sleep", lambda s: None)
    assert client.post("/api/admin/login", json={"password": "spatne"}).status_code == 401
    assert client.get("/api/admin/me").status_code == 401


def test_login_cookie_and_logout(admin):
    assert admin.get("/api/admin/me").status_code == 200
    cookie = admin.cookies.get("casomira_admin")
    assert cookie and len(cookie) > 30
    admin.post("/api/admin/logout")
    assert admin.get("/api/admin/me").status_code == 401


def test_admin_disabled_without_password(tmp_path):
    with TestClient(create_app(db_path=str(tmp_path / "x.db"), api_key="", admin_password="")) as c:
        assert c.post("/api/admin/login", json={"password": ""}).status_code == 503


def test_token_stored_hashed(admin, tmp_path):
    token = admin.cookies.get("casomira_admin")
    conn = sqlite3.connect(tmp_path / "t.db")
    stored = [r[0] for r in conn.execute("SELECT token_hash FROM admin_sessions")]
    assert stored and token not in stored


# ------------------------------------------------------------------ závody

def test_default_race_and_new_race_activation(admin):
    first = active(admin)
    admin.post("/api/passages", json=passage(seq=1))
    r = admin.post("/api/admin/races", json={"name": "Jarní běh", "date": "2026-04-12"}).json()
    assert active(admin) == first                      # nový závod není hned aktivní
    admin.post(f"/api/admin/races/{r['id']}/activate")
    assert active(admin) == r["id"]
    admin.post("/api/passages", json=passage(seq=2))   # jde do nového závodu
    races = {x["id"]: x for x in admin.get("/api/races").json()}
    assert races[first]["passages"] == 1 and races[r["id"]]["passages"] == 1
    assert len(admin.get("/api/passages").json()) == 1
    assert len(admin.get("/api/passages", params={"race_id": first}).json()) == 1


def test_delete_race_needs_force(admin):
    r = admin.post("/api/admin/races", json={"name": "Test"}).json()
    admin.post(f"/api/admin/races/{r['id']}/activate")
    admin.post("/api/passages", json=passage())
    assert admin.delete(f"/api/admin/races/{r['id']}").status_code == 409
    assert admin.delete(f"/api/admin/races/{r['id']}", params={"force": True}).status_code == 200
    assert r["id"] not in [x["id"] for x in admin.get("/api/races").json()]
    assert active(admin) != r["id"]                    # aktivní se přepne na jiný závod


# ------------------------------------------------------------------ průjezdy

def test_delete_and_restore_passages(admin):
    admin.post("/api/passages", json=[passage(seq=1), passage(seq=2, rid="UNI002")])
    ids = [p["id"] for p in admin.get("/api/passages").json()]
    v0 = admin.get("/api/status").json()["admin_version"]
    assert admin.post("/api/admin/passages/delete", json={"ids": [ids[0]]}).json() == {"deleted": 1}
    assert [p["id"] for p in admin.get("/api/passages").json()] == [ids[1]]
    assert admin.get("/api/status").json()["admin_version"] > v0
    deleted = admin.get("/api/admin/passages", params={"deleted": "only"}).json()
    assert [p["id"] for p in deleted] == [ids[0]]
    # brána pošle smazaný záznam znovu -> neobjeví se (duplicitní klíč)
    assert admin.post("/api/passages", json=passage(seq=1)).json()["duplicates"] == 1
    assert len(admin.get("/api/passages").json()) == 1
    admin.post("/api/admin/passages/restore", json={"ids": [ids[0]]})
    assert len(admin.get("/api/passages").json()) == 2


def test_deleted_passage_not_in_results(admin):
    # synchronizované brány (sync) -> čas z hodin bran
    admin.post("/api/passages", json=[
        passage(gate="START", seq=1, time_ms=1000, sent_ms=5000, session="5", sync="AB"),
        passage(gate="START", seq=2, time_ms=3000, sent_ms=5000, session="5", sync="AB")])
    admin.post("/api/passages", json=passage(seq=1, time_ms=9000, sent_ms=9000, sync="AB"))
    assert admin.get("/api/results").json()[0]["total_ms"] == 6000   # poslední start (3000)
    late_start = [p["id"] for p in admin.get("/api/passages", params={"gate": "START"}).json()][1]
    admin.post("/api/admin/passages/delete", json={"ids": [late_start]})
    assert admin.get("/api/results").json()[0]["total_ms"] == 8000   # zbyl start 1000


def test_clear_and_move(admin):
    r = admin.post("/api/admin/races", json={"name": "Druhý"}).json()
    admin.post("/api/passages", json=[passage(seq=1), passage(seq=2)])
    ids = [p["id"] for p in admin.get("/api/passages").json()]
    admin.post("/api/admin/passages/move", json={"ids": ids[:1], "race_id": r["id"]})
    assert len(admin.get("/api/passages", params={"race_id": r["id"]}).json()) == 1
    assert admin.post(f"/api/admin/races/{active(admin)}/clear").json() == {"deleted": 1}
    assert admin.get("/api/passages").json() == []


# ------------------------------------------------------------------ sekce

def test_sections_by_gates_and_time_windows(admin):
    """Dvě etapy se stejnou dvojicí bran (odliší je časové okno) + třetí na
    jiných branách. Celkový čas = součet sekcí."""
    race = active(admin)
    now = int(time.time() * 1000)
    # synchronizované brány: time_ms = sent_ms -> time_est ≈ now
    # posunuté "do minulosti" pomocí sent_ms > time_ms
    def p(gate, seq, rid, ago_s, session):
        return passage(gate=gate, seq=seq, rid=rid, time_ms=100_000, sent_ms=100_000 + ago_s * 1000,
                       session=session)
    admin.post("/api/passages", json=[
        p("START", 1, "UNI001", 600, "5A"), p("START", 2, "UNI001", 300, "5A"),
        p("START", 3, "UNI002", 590, "5A"),
        p("S2", 1, "UNI001", 120, "C0"), p("S2", 2, "UNI002", 115, "C0"),
    ])
    admin.post("/api/passages", json=[
        p("FINISH", 1, "UNI001", 500, "F1"), p("FINISH", 2, "UNI002", 480, "F1"),
        p("FINISH", 3, "UNI001", 250, "F1"),
        p("F2", 1, "UNI001", 60, "D0"),
    ])
    mid = now - 400_000   # hranice mezi 1. a 2. etapou
    admin.post(f"/api/admin/races/{race}/sections",
               json={"name": "Etapa 1", "position": 1, "ends_at": mid})
    admin.post(f"/api/admin/races/{race}/sections",
               json={"name": "Etapa 2", "position": 2, "starts_at": mid})
    admin.post(f"/api/admin/races/{race}/sections",
               json={"name": "Etapa 3", "position": 3, "start_gate": "s2", "finish_gate": "F2"})

    res = admin.get(f"/api/races/{race}/results").json()
    assert [s["name"] for s in res["sections"]] == ["Etapa 1", "Etapa 2", "Etapa 3"]
    e1 = {r["runner_id"]: r for r in res["sections"][0]["results"]}
    assert abs(e1["UNI001"]["total_ms"] - 100_000) < 50
    assert abs(e1["UNI002"]["total_ms"] - 110_000) < 50
    e2 = {r["runner_id"]: r for r in res["sections"][1]["results"]}
    assert abs(e2["UNI001"]["total_ms"] - 50_000) < 50 and "UNI002" not in e2
    ov = {r["runner_id"]: r for r in res["overall"]}
    assert ov["UNI001"]["status"] == "dokončil" and ov["UNI001"]["rank"] == 1
    assert abs(ov["UNI001"]["total_ms"] - 210_000) < 100       # 100 + 50 + 60 s
    assert ov["UNI002"]["status"] == "na trati" and ov["UNI002"]["total_ms"] is None


def test_section_validation_and_crud(admin):
    race = active(admin)
    bad = admin.post(f"/api/admin/races/{race}/sections",
                     json={"name": "X", "starts_at": 2000, "ends_at": 1000})
    assert bad.status_code == 422
    assert admin.post(f"/api/admin/races/{race}/sections",
                      json={"name": "X", "start_gate": "A B"}).status_code == 422
    s = admin.post(f"/api/admin/races/{race}/sections", json={"name": "Okruh", "start_gate": "lap",
                                                              "finish_gate": "LAP"}).json()
    assert s["start_gate"] == "LAP"
    admin.put(f"/api/admin/sections/{s['id']}", json={"name": "Okruh 2", "start_gate": "LAP",
                                                      "finish_gate": "LAP"})
    assert admin.get(f"/api/races/{race}/sections").json()[0]["name"] == "Okruh 2"
    assert admin.delete(f"/api/admin/sections/{s['id']}").status_code == 200
    assert admin.get(f"/api/races/{race}/sections").json() == []


def test_single_gate_lap(admin):
    race = active(admin)
    admin.post(f"/api/admin/races/{race}/sections",
               json={"name": "Okruh", "start_gate": "LAP", "finish_gate": "LAP"})
    admin.post("/api/passages", json=[passage(gate="LAP", seq=1, time_ms=1000, sent_ms=1000, sync="AB"),
                                      passage(gate="LAP", seq=2, time_ms=91000, sent_ms=91000, sync="AB")])
    r = admin.get("/api/results").json()[0]
    assert r["status"] == "dokončil" and r["total_ms"] == 90000 and r["synced"]


# ------------------------------------------------------------------ závodníci

def test_runners_per_race_and_import(admin):
    race = active(admin)
    other = admin.post("/api/admin/races", json={"name": "Jiný"}).json()["id"]
    r = admin.post(f"/api/admin/races/{race}/runners/import", json={"text":
        "ID;Jméno;Kategorie\nUNI001;Jan Novák;M\nUNI002\tJana Malá\tŽ\n\n# komentář\nšpatné id!;X;Y\n"
    }).json()
    assert r["imported"] == 2 and len(r["errors"]) == 1
    runners = admin.get(f"/api/races/{race}/runners").json()
    assert [(x["runner_id"], x["name"], x["category"]) for x in runners] == [
        ("UNI001", "Jan Novák", "M"), ("UNI002", "Jana Malá", "Ž")]
    assert admin.get(f"/api/races/{other}/runners").json() == []   # jiný závod má vlastní seznam
    admin.delete(f"/api/admin/races/{race}/runners/UNI001")
    assert len(admin.get(f"/api/races/{race}/runners").json()) == 1


# ------------------------------------------------------------------ migrace

def test_migrate_previous_version(tmp_path):
    """Databáze z předchozí verze (bez závodů) – průjezdy i závodníci přejdou do závodu 1."""
    path = tmp_path / "old.db"
    conn = sqlite3.connect(path)
    conn.executescript("""
        CREATE TABLE passages (id INTEGER PRIMARY KEY AUTOINCREMENT, gate TEXT NOT NULL,
          session TEXT NOT NULL, seq INTEGER NOT NULL, runner_id TEXT NOT NULL, epc TEXT NOT NULL,
          time_ms INTEGER NOT NULL, first_ms INTEGER NOT NULL, last_ms INTEGER NOT NULL,
          rssi_max INTEGER NOT NULL, reads INTEGER NOT NULL, sent_ms INTEGER,
          received_at INTEGER NOT NULL, time_est INTEGER, sync TEXT, UNIQUE (gate, session, seq));
        CREATE TABLE runners (runner_id TEXT PRIMARY KEY, name TEXT NOT NULL DEFAULT '',
          category TEXT NOT NULL DEFAULT '');
        INSERT INTO passages (gate, session, seq, runner_id, epc, time_ms, first_ms, last_ms,
          rssi_max, reads, received_at, time_est) VALUES ('FINISH','A1',1,'UNI001','00',1,1,1,-50,1,0,0);
        INSERT INTO runners VALUES ('UNI001', 'Jan Novák', 'M');
    """)
    conn.close()
    with TestClient(create_app(db_path=str(path), api_key="", admin_password=PW)) as c:
        c.post("/api/admin/login", json={"password": PW})
        rows = c.get("/api/passages").json()
        assert len(rows) == 1 and rows[0]["name"] == "Jan Novák"
        races = c.get("/api/races").json()
        assert len(races) == 1 and races[0]["active"] == 1 and races[0]["passages"] == 1
