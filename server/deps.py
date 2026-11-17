"""Společné závislosti pro FastAPI (připojení k databázi)."""

from contextlib import closing
from typing import Annotated

import sqlite3
from fastapi import Depends, Request

import db


def get_db(request: Request):
    with closing(db.connect(request.app.state.db_path)) as conn:
        yield conn


DB = Annotated[sqlite3.Connection, Depends(get_db)]
