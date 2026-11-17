import sys
import time
from pathlib import Path

import pytest
from fastapi.testclient import TestClient

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from main import create_app  # noqa: E402


def passage(gate="FINISH", seq=1, rid="UNI004", time_ms=10000, sent_ms=None, session="A1B2C3D4"):
    p = {"gate": gate, "session": session, "seq": seq, "id": rid,
         "epc": "000000000000554E49303034", "time_ms": time_ms,
         "first_ms": time_ms - 100, "last_ms": time_ms + 100,
         "rssi_max": -50, "reads": 12}
    if sent_ms is not None:
        p["sent_ms"] = sent_ms
    return p


ADMIN_PASSWORD = "admin-heslo"


def login(c):
    r = c.post("/api/admin/login", json={"password": ADMIN_PASSWORD})
    assert r.status_code == 200, r.text


@pytest.fixture
def client(tmp_path):
    app = create_app(db_path=str(tmp_path / "test.db"), api_key="", admin_password=ADMIN_PASSWORD)
    with TestClient(app) as c:
        login(c)          # seznam průjezdů je jen pro administrátora
        yield c


def test_post_single_and_list(client):
    r = client.post("/api/passages", json=passage())
    assert r.status_code == 200
    assert r.json() == {"inserted": 1, "duplicates": 0}
    rows = client.get("/api/passages").json()
    assert len(rows) == 1
    assert rows[0]["runner_id"] == "UNI004"
    assert rows[0]["time_est"] is None  # bez sent_ms nelze odhadnout


def test_duplicate_is_ignored(client):
    client.post("/api/passages", json=passage())
    r = client.post("/api/passages", json=[passage(), passage(seq=2)])
    assert r.json() == {"inserted": 1, "duplicates": 1}
    assert len(client.get("/api/passages").json()) == 2


def test_same_seq_new_session_is_new_passage(client):
    client.post("/api/passages", json=passage())
    r = client.post("/api/passages", json=passage(session="DEADBEEF"))
    assert r.json()["inserted"] == 1


def test_validation(client):
    bad = passage()
    bad["rssi_max"] = 500
    assert client.post("/api/passages", json=bad).status_code == 422
    bad = passage()
    bad["gate"] = "FIN;DROP"
    assert client.post("/api/passages", json=bad).status_code == 422
    assert client.post("/api/passages", json=[passage(seq=i) for i in range(1, 52)]).status_code == 413


def test_api_key(tmp_path):
    app = create_app(db_path=str(tmp_path / "k.db"), api_key="tajne")
    with TestClient(app) as c:
        assert c.post("/api/passages", json=passage()).status_code == 401
        r = c.post("/api/passages", json=passage(), headers={"X-Api-Key": "tajne"})
        assert r.status_code == 200
        # API klíč bran se pro čtení nepoužívá; průjezdy čte jen přihlášený administrátor
        assert c.get("/api/passages").status_code == 401


def test_time_estimate(client):
    before = int(time.time() * 1000)
    client.post("/api/passages", json=passage(time_ms=10000, sent_ms=12500))
    after = int(time.time() * 1000)
    est = client.get("/api/passages").json()[0]["time_est"]
    assert before - 2500 <= est <= after - 2500


def test_time_estimate_millis_wrap(client):
    # průchod těsně před přetečením millis(), odesláno po přetečení
    before = int(time.time() * 1000)
    client.post("/api/passages", json=passage(time_ms=2**32 - 1000, sent_ms=500))
    est = client.get("/api/passages").json()[0]["time_est"]
    assert before - 1500 - 50 <= est <= before - 1500 + 1000


def test_after_id_and_gate_filter(client):
    client.post("/api/passages", json=[passage(gate="START", seq=1), passage(seq=1), passage(seq=2)])
    rows = client.get("/api/passages", params={"after_id": 1}).json()
    assert [r["id"] for r in rows] == [2, 3]
    assert len(client.get("/api/passages", params={"gate": "start"}).json()) == 1


def test_runners_and_results(client):
    # START brána: UNI001 a UNI002 startují; FINISH: UNI002 doběhne dřív
    client.post("/api/passages", json=[
        passage(gate="START", seq=1, rid="UNI001", time_ms=1000, sent_ms=100000, session="5A"),
        passage(gate="START", seq=2, rid="UNI002", time_ms=1000, sent_ms=100000, session="5A"),
        passage(gate="START", seq=3, rid="UNI003", time_ms=1000, sent_ms=100000, session="5A"),
    ])
    client.post("/api/passages", json=[
        passage(seq=1, rid="UNI002", time_ms=50000, sent_ms=50000),   # cíl teď
        passage(seq=2, rid="UNI001", time_ms=50000, sent_ms=50000),
        passage(seq=3, rid="UNI009", time_ms=50000, sent_ms=50000),   # bez startu
    ])
    login(client)
    race_id = client.get("/api/status").json()["active_race"]["id"]
    r = client.put(f"/api/admin/races/{race_id}/runners/UNI002",
                   json={"name": "Jana Nováková", "category": "Ž"})
    assert r.status_code == 200

    res = client.get("/api/results").json()
    by_id = {r["runner_id"]: r for r in res}
    assert by_id["UNI001"]["status"] == "dokončil"
    assert by_id["UNI003"]["status"] == "na trati"
    assert by_id["UNI009"]["status"] == "bez startu"
    assert by_id["UNI002"]["name"] == "Jana Nováková"
    # start byl ~99 s před odesláním, cíl ~0 s -> čas ~99 s
    assert 98000 <= by_id["UNI002"]["total_ms"] <= 100500
    assert [r["rank"] for r in res[:2]] == [1, 2]
    assert res[2]["rank"] is None

    names = {r["runner_id"]: r["name"] for r in client.get("/api/passages").json()}
    assert names["UNI002"] == "Jana Nováková"


def test_status_and_index(client):
    client.post("/api/passages", json=[passage(gate="START"), passage()])
    st = client.get("/api/status").json()
    assert {g["gate"] for g in st["gates"]} == {"START", "FINISH"}
    assert client.get("/").status_code == 200


def test_synced_results_use_gate_clocks(client):
    """Se stejným sync se čas počítá z time_ms bran, ne z času přijetí."""
    # time_ms jsou ve společném čase bran (po ESP-NOW synchronizaci): závodník
    # běžel přesně 61 234 ms. Odhad z času přijetí (time_est) by tu dal jen
    # pár set ms, protože test posílá oba průchody hned po sobě.
    client.post("/api/passages", json=[
        dict(passage(gate="START", seq=1, rid="UNI001", time_ms=100000, sent_ms=100500,
                     session="5A"), sync="AAAA0001"),
        dict(passage(gate="START", seq=2, rid="UNI002", time_ms=100000, sent_ms=100500,
                     session="5A"), sync=""),           # start bez synchronizace
    ])
    client.post("/api/passages", json=[
        dict(passage(seq=1, rid="UNI001", time_ms=161234, sent_ms=161534), sync="aaaa0001"),
        dict(passage(seq=2, rid="UNI002", time_ms=161234, sent_ms=161534), sync="AAAA0001"),
    ])
    res = {r["runner_id"]: r for r in client.get("/api/results").json()}
    assert res["UNI001"]["synced"] is True
    assert res["UNI001"]["total_ms"] == 61234
    assert res["UNI002"]["synced"] is False      # start bez sync -> odhad
    assert res["UNI002"]["total_ms"] != 61234


def test_synced_results_millis_wrap(client):
    client.post("/api/passages", json=dict(
        passage(gate="START", rid="UNI001", time_ms=2**32 - 1000, sent_ms=2**32 - 900, session="5A"),
        sync="AB"))
    client.post("/api/passages", json=dict(
        passage(rid="UNI001", time_ms=4000, sent_ms=4100), sync="AB"))
    r = client.get("/api/results").json()[0]
    assert r["synced"] and r["total_ms"] == 5000


def test_status_shows_sync(client):
    client.post("/api/passages", json=dict(passage(), sync="AAAA0001"))
    assert client.get("/api/status").json()["gates"][0]["sync"] == "AAAA0001"


def test_migrate_old_database(tmp_path):
    """Databáze ze starší verze (bez sloupce sync) se doplní a data zůstanou."""
    import sqlite3
    path = tmp_path / "old.db"
    conn = sqlite3.connect(path)
    conn.executescript("""
        CREATE TABLE passages (id INTEGER PRIMARY KEY AUTOINCREMENT, gate TEXT NOT NULL,
          session TEXT NOT NULL, seq INTEGER NOT NULL, runner_id TEXT NOT NULL, epc TEXT NOT NULL,
          time_ms INTEGER NOT NULL, first_ms INTEGER NOT NULL, last_ms INTEGER NOT NULL,
          rssi_max INTEGER NOT NULL, reads INTEGER NOT NULL, sent_ms INTEGER,
          received_at INTEGER NOT NULL, time_est INTEGER, UNIQUE (gate, session, seq));
        INSERT INTO passages (gate, session, seq, runner_id, epc, time_ms, first_ms, last_ms,
          rssi_max, reads, received_at) VALUES ('FINISH','A1',1,'UNI001','00',1,1,1,-50,1,0);
    """)
    conn.close()
    app = create_app(db_path=str(path), api_key="", admin_password=ADMIN_PASSWORD)
    with TestClient(app) as c:
        login(c)
        assert len(c.get("/api/passages").json()) == 1
        assert c.post("/api/passages", json=dict(passage(seq=2), sync="AB")).status_code == 200
        assert c.get("/api/passages").json()[1]["sync"] == "AB"
