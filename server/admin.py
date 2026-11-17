"""Administrace – přihlášení a správa závodů, sekcí, průjezdů a závodníků.

Přístup chrání heslo z proměnné prostředí CASOMIRA_ADMIN_PASSWORD (bez něj
je administrace vypnutá). Po přihlášení dostane prohlížeč cookie
s náhodným tokenem (HttpOnly, SameSite=Strict), v databázi je jen jeho hash.
"""

import hashlib
import hmac
import re
import secrets
import time
from typing import Optional

from fastapi import APIRouter, Depends, HTTPException, Request, Response
from pydantic import BaseModel, Field, model_validator

import db
from deps import DB

COOKIE = "casomira_admin"
SESSION_TTL_MS = 12 * 3600 * 1000      # přihlášení platí 12 hodin
GATE_PATTERN = r"^[A-Za-z0-9_-]{1,16}$"
RUNNER_ID_PATTERN = re.compile(r"^[A-Za-z0-9_-]{1,32}$")


def _hash(token: str) -> str:
    return hashlib.sha256(token.encode()).hexdigest()


def require_admin(request: Request, conn: DB) -> None:
    token = request.cookies.get(COOKIE)
    if token:
        row = conn.execute("SELECT expires_at FROM admin_sessions WHERE token_hash = ?",
                           (_hash(token),)).fetchone()
        if row and row["expires_at"] > db.now_ms():
            return
    raise HTTPException(status_code=401, detail="Nepřihlášen")


# ------------------------------------------------------------------ modely

class LoginIn(BaseModel):
    password: str = Field(max_length=200)


class RaceIn(BaseModel):
    name: str = Field(min_length=1, max_length=100)
    date: str = Field(default="", max_length=20)
    note: str = Field(default="", max_length=500)


class SectionIn(BaseModel):
    name: str = Field(min_length=1, max_length=100)
    position: int = Field(default=0, ge=0, le=1000)
    start_gate: str = Field(default="START", pattern=GATE_PATTERN)
    finish_gate: str = Field(default="FINISH", pattern=GATE_PATTERN)
    starts_at: Optional[int] = Field(default=None, ge=0)   # Unix ms
    ends_at: Optional[int] = Field(default=None, ge=0)

    @model_validator(mode="after")
    def check_window(self):
        if self.starts_at is not None and self.ends_at is not None and self.ends_at <= self.starts_at:
            raise ValueError("Konec sekce musí být po jejím začátku")
        return self


class RunnerIn(BaseModel):
    name: str = Field(default="", max_length=100)
    category: str = Field(default="", max_length=50)


class IdsIn(BaseModel):
    ids: list[int] = Field(min_length=1, max_length=5000)


class MoveIn(IdsIn):
    race_id: int


class ImportIn(BaseModel):
    text: str = Field(max_length=200_000)


# ------------------------------------------------------------------ pomocné

def _race_or_404(conn, race_id: int):
    row = conn.execute("SELECT * FROM races WHERE id = ?", (race_id,)).fetchone()
    if not row:
        raise HTTPException(status_code=404, detail="Závod neexistuje")
    return row


def _placeholders(n: int) -> str:
    return ",".join("?" * n)


# ------------------------------------------------------------------ přihlášení

auth = APIRouter(prefix="/api/admin", tags=["administrace"])


@auth.post("/login")
def login(body: LoginIn, request: Request, response: Response, conn: DB):
    password = request.app.state.admin_password
    if not password:
        raise HTTPException(status_code=503,
                            detail="Administrace je vypnutá – nastav CASOMIRA_ADMIN_PASSWORD")
    if not hmac.compare_digest(body.password.encode(), password.encode()):
        time.sleep(1)  # zpomalit zkoušení hesel
        raise HTTPException(status_code=401, detail="Špatné heslo")

    token = secrets.token_urlsafe(32)
    now = db.now_ms()
    with conn:
        conn.execute("DELETE FROM admin_sessions WHERE expires_at < ?", (now,))
        conn.execute("INSERT INTO admin_sessions VALUES (?, ?, ?)",
                     (_hash(token), now, now + SESSION_TTL_MS))
    response.set_cookie(COOKIE, token, max_age=SESSION_TTL_MS // 1000, httponly=True,
                        samesite="strict", path="/")
    return {"ok": True}


@auth.post("/logout")
def logout(request: Request, response: Response, conn: DB):
    token = request.cookies.get(COOKIE)
    if token:
        with conn:
            conn.execute("DELETE FROM admin_sessions WHERE token_hash = ?", (_hash(token),))
    response.delete_cookie(COOKIE, path="/")
    return {"ok": True}


@auth.get("/me", dependencies=[Depends(require_admin)])
def me():
    return {"admin": True}


# ------------------------------------------------------------------ správa (vyžaduje přihlášení)

router = APIRouter(prefix="/api/admin", tags=["administrace"],
                   dependencies=[Depends(require_admin)])


# --- závody

@router.post("/races")
def create_race(body: RaceIn, conn: DB):
    with conn:
        race_id = conn.execute(
            "INSERT INTO races (name, date, note, created_at) VALUES (?, ?, ?, ?)",
            (body.name, body.date, body.note, db.now_ms())).lastrowid
        db.bump_version(conn)
    return dict(_race_or_404(conn, race_id))


@router.put("/races/{race_id}")
def update_race(race_id: int, body: RaceIn, conn: DB):
    _race_or_404(conn, race_id)
    with conn:
        conn.execute("UPDATE races SET name = ?, date = ?, note = ? WHERE id = ?",
                     (body.name, body.date, body.note, race_id))
        db.bump_version(conn)
    return dict(_race_or_404(conn, race_id))


@router.post("/races/{race_id}/activate")
def activate_race(race_id: int, conn: DB):
    """Nové průjezdy z bran se budou ukládat do tohoto závodu."""
    _race_or_404(conn, race_id)
    with conn:
        conn.execute("UPDATE races SET active = (id = ?)", (race_id,))
        db.bump_version(conn)
    return {"active": race_id}


@router.post("/races/{race_id}/clear")
def clear_race(race_id: int, conn: DB):
    """Smaže (skryje) všechny průjezdy závodu – např. po zkušebním měření."""
    _race_or_404(conn, race_id)
    with conn:
        n = conn.execute("UPDATE passages SET deleted_at = ? WHERE race_id = ? AND deleted_at IS NULL",
                         (db.now_ms(), race_id)).rowcount
        db.bump_version(conn)
    return {"deleted": n}


@router.delete("/races/{race_id}")
def delete_race(race_id: int, conn: DB, force: bool = False):
    """Smaže závod včetně sekcí a závodníků. Má-li průjezdy, je potřeba force=true
    a průjezdy se smažou NATRVALO."""
    _race_or_404(conn, race_id)
    n = conn.execute("SELECT COUNT(*) FROM passages WHERE race_id = ?", (race_id,)).fetchone()[0]
    if n and not force:
        raise HTTPException(status_code=409,
                            detail=f"Závod má {n} průjezdů – smazat lze jen s potvrzením (force)")
    with conn:
        conn.execute("DELETE FROM races WHERE id = ?", (race_id,))  # kaskáda: sekce, závodníci, průjezdy
        db.bump_version(conn)
    db.ensure_active_race(conn)
    return {"deleted": race_id, "passages": n}


# --- sekce

@router.post("/races/{race_id}/sections")
def create_section(race_id: int, body: SectionIn, conn: DB):
    _race_or_404(conn, race_id)
    with conn:
        sid = conn.execute(
            """INSERT INTO sections (race_id, name, position, start_gate, finish_gate, starts_at, ends_at)
               VALUES (?, ?, ?, ?, ?, ?, ?)""",
            (race_id, body.name, body.position, body.start_gate.upper(), body.finish_gate.upper(),
             body.starts_at, body.ends_at)).lastrowid
        db.bump_version(conn)
    return dict(conn.execute("SELECT * FROM sections WHERE id = ?", (sid,)).fetchone())


@router.put("/sections/{section_id}")
def update_section(section_id: int, body: SectionIn, conn: DB):
    with conn:
        n = conn.execute(
            """UPDATE sections SET name = ?, position = ?, start_gate = ?, finish_gate = ?,
                                   starts_at = ?, ends_at = ? WHERE id = ?""",
            (body.name, body.position, body.start_gate.upper(), body.finish_gate.upper(),
             body.starts_at, body.ends_at, section_id)).rowcount
        if not n:
            raise HTTPException(status_code=404, detail="Sekce neexistuje")
        db.bump_version(conn)
    return dict(conn.execute("SELECT * FROM sections WHERE id = ?", (section_id,)).fetchone())


@router.delete("/sections/{section_id}")
def delete_section(section_id: int, conn: DB):
    with conn:
        if not conn.execute("DELETE FROM sections WHERE id = ?", (section_id,)).rowcount:
            raise HTTPException(status_code=404, detail="Sekce neexistuje")
        db.bump_version(conn)
    return {"deleted": section_id}


# --- průjezdy

@router.get("/passages")
def list_passages(conn: DB, race_id: Optional[int] = None, deleted: str = "all",
                  runner_id: Optional[str] = None, gate: Optional[str] = None,
                  limit: int = 1000, offset: int = 0):
    """Průjezdy závodu včetně smazaných (deleted = all / only / none), nejnovější první."""
    race_id = race_id or db.active_race_id(conn)
    sql = """SELECT p.*, COALESCE(r.name, '') AS name, COALESCE(r.category, '') AS category
             FROM passages p
             LEFT JOIN runners r ON r.race_id = p.race_id AND r.runner_id = p.runner_id
             WHERE p.race_id = ?"""
    args: list = [race_id]
    if deleted == "only":
        sql += " AND p.deleted_at IS NOT NULL"
    elif deleted == "none":
        sql += " AND p.deleted_at IS NULL"
    if runner_id:
        sql += " AND p.runner_id = ?"
        args.append(runner_id)
    if gate:
        sql += " AND p.gate = ?"
        args.append(gate.upper())
    sql += " ORDER BY p.id DESC LIMIT ? OFFSET ?"
    args += [min(max(limit, 1), 5000), max(offset, 0)]
    return [dict(r) for r in conn.execute(sql, args)]


@router.post("/passages/delete")
def delete_passages(body: IdsIn, conn: DB):
    with conn:
        n = conn.execute(f"UPDATE passages SET deleted_at = ? WHERE deleted_at IS NULL "
                         f"AND id IN ({_placeholders(len(body.ids))})",
                         [db.now_ms(), *body.ids]).rowcount
        db.bump_version(conn)
    return {"deleted": n}


@router.post("/passages/restore")
def restore_passages(body: IdsIn, conn: DB):
    with conn:
        n = conn.execute(f"UPDATE passages SET deleted_at = NULL WHERE deleted_at IS NOT NULL "
                         f"AND id IN ({_placeholders(len(body.ids))})", body.ids).rowcount
        db.bump_version(conn)
    return {"restored": n}


@router.post("/passages/move")
def move_passages(body: MoveIn, conn: DB):
    """Přesune průjezdy do jiného závodu (např. když se zapomněl přepnout aktivní závod)."""
    _race_or_404(conn, body.race_id)
    with conn:
        n = conn.execute(f"UPDATE passages SET race_id = ? WHERE id IN ({_placeholders(len(body.ids))})",
                         [body.race_id, *body.ids]).rowcount
        db.bump_version(conn)
    return {"moved": n}


# --- závodníci

@router.put("/races/{race_id}/runners/{runner_id}")
def put_runner(race_id: int, runner_id: str, body: RunnerIn, conn: DB):
    _race_or_404(conn, race_id)
    if not RUNNER_ID_PATTERN.match(runner_id):
        raise HTTPException(status_code=422, detail="Neplatné ID závodníka")
    with conn:
        conn.execute("""INSERT INTO runners (race_id, runner_id, name, category) VALUES (?, ?, ?, ?)
                        ON CONFLICT(race_id, runner_id) DO UPDATE
                        SET name = excluded.name, category = excluded.category""",
                     (race_id, runner_id, body.name, body.category))
        db.bump_version(conn)
    return {"race_id": race_id, "runner_id": runner_id, **body.model_dump()}


@router.delete("/races/{race_id}/runners/{runner_id}")
def delete_runner(race_id: int, runner_id: str, conn: DB):
    with conn:
        conn.execute("DELETE FROM runners WHERE race_id = ? AND runner_id = ?", (race_id, runner_id))
        db.bump_version(conn)
    return {"deleted": runner_id}


@router.post("/races/{race_id}/runners/import")
def import_runners(race_id: int, body: ImportIn, conn: DB):
    """Hromadný import: jeden závodník na řádek "ID;Jméno;Kategorie"
    (oddělovač ; , nebo tabulátor). Existující závodníci se přepíšou."""
    _race_or_404(conn, race_id)
    ok, errors = 0, []
    with conn:
        for i, line in enumerate(body.text.splitlines(), start=1):
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            parts = [p.strip() for p in re.split(r"[;\t,]", line, maxsplit=2)]
            parts += [""] * (3 - len(parts))
            rid, name, cat = parts[0], parts[1][:100], parts[2][:50]
            if i == 1 and rid.lower() in ("id", "čip", "cip", "runner_id", "číslo"):
                continue                     # hlavička tabulky
            if not RUNNER_ID_PATTERN.match(rid):
                errors.append(f"řádek {i}: neplatné ID \"{rid}\"")
                continue
            conn.execute("""INSERT INTO runners (race_id, runner_id, name, category) VALUES (?, ?, ?, ?)
                            ON CONFLICT(race_id, runner_id) DO UPDATE
                            SET name = excluded.name, category = excluded.category""",
                         (race_id, rid, name, cat))
            ok += 1
        db.bump_version(conn)
    return {"imported": ok, "errors": errors}
