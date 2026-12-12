"""Durable project sessions and coding checkpoints shared by the desktop and CLI."""

import json
import os
import sqlite3
import threading
import time
from pathlib import Path
from typing import Any


def _activity_event_summary(row: tuple[int, str | None, float]) -> dict[str, Any]:
    """Render one persisted event using the same bounded shape on every activity surface."""
    index, payload, created_at = row
    if payload is None:
        return {"index": index, "kind": "event", "text": "Activity details exceed the display limit.",
                "model": "", "data": {}, "created_at": created_at, "truncated": True}
    event = json.loads(payload)
    event = event if isinstance(event, dict) else {}
    data = event.get("data", {})
    data = data if isinstance(data, dict) else {}
    args = data.get("arguments", {})
    args = args if isinstance(args, dict) else {}
    safe_data: dict[str, Any] = {}
    for key in ("step", "action", "verdict", "unsubstantiated_rejection"):
        value = data.get(key)
        if isinstance(value, str):
            safe_data[key] = value[:512]
        elif isinstance(value, (int, float, bool)):
            safe_data[key] = value
    for key in ("action", "path", "query"):
        if isinstance(args.get(key), str):
            safe_data[key] = args[key][:512]
    if type(args.get("source_index")) is int:
        safe_data["source_index"] = args["source_index"]
    if isinstance(data.get("sources"), list):
        safe_data["sources"] = [
            {"url": str(source.get("url", ""))[:512], "backend": str(source.get("backend", ""))[:80]}
            for source in data["sources"][:8] if isinstance(source, dict)
        ]
    return {"index": index, "kind": str(event.get("kind", "event"))[:80],
            "text": str(event.get("text", ""))[:2048], "model": str(event.get("model", ""))[:160],
            "data": safe_data, "created_at": created_at}


class TaskCheckpointStore:
    """SQLite WAL durable task store surviving service restarts & OS switches."""

    def __init__(self, db_path: Path):
        self.db_path = Path(db_path).expanduser().resolve()
        self.db_path.parent.mkdir(parents=True, exist_ok=True)
        self._owner_file = self.db_path.with_name(self.db_path.name + '.owner.lock').open('a+b')
        try:
            self._owner_file.seek(0, os.SEEK_END)
            if self._owner_file.tell() == 0:
                self._owner_file.write(b'\0')
                self._owner_file.flush()
            self._owner_file.seek(0)
            if os.name == 'nt':
                import msvcrt
                msvcrt.locking(self._owner_file.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(self._owner_file.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as error:
            self._owner_file.close()
            raise RuntimeError(f'Another AiDualOS runtime owns the task store: {self.db_path}') from error
        try:
            self._initialize()
        except BaseException:
            if hasattr(self, '_conn'):
                self._conn.close()
            self._owner_file.close()
            raise

    def _initialize(self) -> None:
        self._conn = sqlite3.connect(self.db_path, check_same_thread=False)
        self._conn.execute("PRAGMA journal_mode=WAL;")
        self._conn.execute(
            """
            CREATE TABLE IF NOT EXISTS tasks (
                task_id TEXT PRIMARY KEY,
                idempotency_key TEXT UNIQUE,
                status TEXT NOT NULL,
                payload_json TEXT NOT NULL,
                result_json TEXT,
                updated_at REAL NOT NULL
            )
            """
        )
        self._conn.execute("PRAGMA foreign_keys=ON;")
        self._conn.create_function("normpath", 1, os.path.normcase, deterministic=True)
        self._lock = threading.RLock()
        columns = {row[1] for row in self._conn.execute("PRAGMA table_info(tasks)")}
        if "thread_id" not in columns:
            self._conn.execute("ALTER TABLE tasks ADD COLUMN thread_id TEXT")
        if "project_root" not in columns:
            self._conn.execute("ALTER TABLE tasks ADD COLUMN project_root TEXT")
        self._conn.executescript(
            """
            CREATE TABLE IF NOT EXISTS threads (
                thread_id TEXT PRIMARY KEY,
                project_root TEXT NOT NULL,
                title TEXT NOT NULL,
                created_at REAL NOT NULL,
                updated_at REAL NOT NULL
            );
            CREATE TABLE IF NOT EXISTS thread_turns (
                turn_id INTEGER PRIMARY KEY AUTOINCREMENT,
                thread_id TEXT NOT NULL REFERENCES threads(thread_id) ON DELETE CASCADE,
                task_id TEXT NOT NULL,
                role TEXT NOT NULL,
                model TEXT NOT NULL DEFAULT '',
                text TEXT NOT NULL,
                created_at REAL NOT NULL,
                UNIQUE(task_id, role)
            );
            CREATE INDEX IF NOT EXISTS idx_thread_turns_thread ON thread_turns(thread_id, turn_id);
            CREATE TABLE IF NOT EXISTS task_events (
                task_id TEXT NOT NULL,
                event_index INTEGER NOT NULL,
                payload_json TEXT NOT NULL,
                created_at REAL NOT NULL,
                PRIMARY KEY(task_id, event_index)
            );
            """
        )
        thread_columns = {row[1] for row in self._conn.execute("PRAGMA table_info(threads)")}
        if "project_revision" not in thread_columns:
            self._conn.execute("ALTER TABLE threads ADD COLUMN project_revision INTEGER NOT NULL DEFAULT 0")
        self._conn.commit()
        self.reconcile_inflight_tasks()

    def upsert_task(self, task_id: str, idempotency_key: str, status: str, payload: dict[str, Any],
                    result: dict[str, Any] | None = None, *, thread_id: str = "",
                    project_root: str = "", turn: tuple[str, str, str] | None = None) -> None:
        with self._lock, self._conn:
            self._conn.execute(
                """
                INSERT INTO tasks(task_id, idempotency_key, status, payload_json, result_json, updated_at, thread_id, project_root)
                VALUES (?, ?, ?, ?, ?, ?, ?, ?)
                ON CONFLICT(task_id) DO UPDATE SET
                  status=excluded.status,
                  payload_json=excluded.payload_json,
                  result_json=excluded.result_json,
                  updated_at=excluded.updated_at,
                  thread_id=excluded.thread_id,
                  project_root=excluded.project_root
                """,
                (task_id, idempotency_key, status, json.dumps(payload, ensure_ascii=False),
                 json.dumps(result, ensure_ascii=False) if result is not None else None, time.time(),
                 thread_id or None, project_root or None),
            )
            if turn is not None:
                role, text, model = turn
                self._conn.execute(
                    "INSERT OR IGNORE INTO thread_turns(thread_id,task_id,role,model,text,created_at) VALUES(?,?,?,?,?,?)",
                    (thread_id, task_id, role, model[:160], text[:200_000], time.time()),
                )
                self._conn.execute("UPDATE threads SET updated_at=? WHERE thread_id=?", (time.time(), thread_id))

    def get_by_idempotency(self, idempotency_key: str) -> dict[str, Any] | None:
        with self._lock:
            row = self._conn.execute(
                "SELECT task_id, status, result_json, thread_id, project_root FROM tasks WHERE idempotency_key = ?",
                (idempotency_key,),
            ).fetchone()
        if not row:
            return None
        return {"task_id": row[0], "status": row[1], "result": json.loads(row[2]) if row[2] else None,
                "thread_id": row[3] or "", "project_root": row[4] or ""}

    def ensure_thread(self, thread_id: str, project_root: str, title: str) -> dict[str, Any]:
        if not thread_id or thread_id in {".", ".."} or len(thread_id) > 128 or any(ch not in "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-" for ch in thread_id):
            raise ValueError("thread_id must contain 1 to 128 letters, digits, dots, underscores or hyphens.")
        root = str(Path(project_root).expanduser().resolve())
        now = time.time()
        with self._lock:
            row = self._conn.execute("SELECT project_root,title,created_at,updated_at,project_revision FROM threads WHERE thread_id=?", (thread_id,)).fetchone()
            if row:
                if os.path.normcase(str(Path(row[0]).resolve())) != os.path.normcase(root):
                    raise ValueError("This thread is already bound to a different project folder.")
                return {"thread_id": thread_id, "project_root": root, "title": row[1], "created_at": row[2], "updated_at": row[3], "project_revision": row[4]}
            self._conn.execute("INSERT INTO threads(thread_id,project_root,title,created_at,updated_at) VALUES(?,?,?,?,?)",
                                (thread_id, root, (title or "Project session")[:160], now, now))
            self._conn.commit()
        return {"thread_id": thread_id, "project_root": root, "title": (title or "Project session")[:160],
                "created_at": now, "updated_at": now, "project_revision": 0}

    def model_profile(self, thread_id: str) -> str:
        with self._lock:
            rows = self._conn.execute(
                "SELECT payload_json FROM tasks WHERE thread_id=? ORDER BY rowid DESC", (thread_id,),
            )
            for (payload,) in rows:
                profile = json.loads(payload).get("model_profile_id")
                if isinstance(profile, str) and profile:
                    return profile
        return ""

    def append_turn(self, thread_id: str, task_id: str, role: str, text: str, model: str = "") -> None:
        if role not in {"user", "assistant", "error"}:
            raise ValueError("Unsupported conversation role.")
        now = time.time()
        with self._lock:
            self._conn.execute("INSERT OR IGNORE INTO thread_turns(thread_id,task_id,role,model,text,created_at) VALUES(?,?,?,?,?,?)",
                               (thread_id, task_id, role, model[:160], text[:200_000], now))
            self._conn.execute("UPDATE threads SET updated_at=? WHERE thread_id=?", (now, thread_id))
            self._conn.commit()

    def load_thread(self, thread_id: str, limit: int = 100) -> dict[str, Any] | None:
        with self._lock:
            thread = self._conn.execute("SELECT thread_id,project_root,title,created_at,updated_at,project_revision FROM threads WHERE thread_id=?",
                                        (thread_id,)).fetchone()
            if not thread:
                return None
            rows = self._conn.execute(
                "SELECT task_id,role,model,text,created_at FROM thread_turns WHERE thread_id=? ORDER BY turn_id DESC LIMIT ?",
                (thread_id, max(1, min(int(limit), 500))),
            ).fetchall()
            tasks = self._conn.execute(
                "SELECT task_id,status,updated_at,result_json FROM tasks WHERE thread_id=? ORDER BY updated_at DESC LIMIT 50",
                (thread_id,),
            ).fetchall()

        rows.reverse()
        return {"thread_id": thread[0], "project_root": thread[1], "title": thread[2],
                "created_at": thread[3], "updated_at": thread[4], "project_revision": thread[5],
                "model_profile_id": self.model_profile(thread_id),
                "turns": [{"task_id": r[0], "role": r[1], "model": r[2], "text": r[3], "created_at": r[4]} for r in rows],
                "tasks": [{"task_id": r[0], "status": r[1], "updated_at": r[2],
                           "result": json.loads(r[3]) if r[3] else None} for r in tasks]}

    def latest_assistant_turn(self, thread_id: str) -> tuple[str, str] | None:
        with self._lock:
            return self._conn.execute(
                "SELECT task_id,substr(text,1,1201) FROM thread_turns WHERE thread_id=? AND role='assistant' "
                "ORDER BY turn_id DESC LIMIT 1", (thread_id,),
            ).fetchone()

    def list_threads(self, project_root: str = "", limit: int = 100) -> list[dict[str, Any]]:
        with self._lock:
            if project_root:
                root = str(Path(project_root).expanduser().resolve())
                rows = self._conn.execute(
                    "SELECT thread_id,project_root,title,created_at,updated_at,project_revision FROM threads WHERE normpath(project_root)=? ORDER BY updated_at DESC LIMIT ?",
                    (os.path.normcase(root), max(1, min(int(limit), 500))),
                ).fetchall()
            else:
                rows = self._conn.execute(
                    "SELECT thread_id,project_root,title,created_at,updated_at,project_revision FROM threads ORDER BY updated_at DESC LIMIT ?",
                    (max(1, min(int(limit), 500)),),
                ).fetchall()
        return [{"thread_id": r[0], "project_root": r[1], "title": r[2], "created_at": r[3], "updated_at": r[4], "project_revision": r[5],
                 "model_profile_id": self.model_profile(r[0])} for r in rows]

    def append_event(self, task_id: str, event: dict[str, Any]) -> None:
        payload = json.dumps(event, ensure_ascii=False)
        with self._lock:
            index = self._conn.execute("SELECT COALESCE(MAX(event_index),0)+1 FROM task_events WHERE task_id=?", (task_id,)).fetchone()[0]
            self._conn.execute("INSERT INTO task_events(task_id,event_index,payload_json,created_at) VALUES(?,?,?,?)",
                               (task_id, index, payload, time.time()))
            self._conn.commit()

    def get_task(self, task_id: str) -> dict[str, Any] | None:
        with self._lock:
            row = self._conn.execute("SELECT status,payload_json,result_json,thread_id,project_root FROM tasks WHERE task_id=?", (task_id,)).fetchone()
        if not row:
            return None
        return {"task_id": task_id, "status": row[0], "payload": json.loads(row[1]),
                "result": json.loads(row[2]) if row[2] else None, "thread_id": row[3] or "", "project_root": row[4] or ""}

    def list_tasks(self, project_root: str = "", limit: int = 100) -> list[dict[str, Any]]:
        with self._lock:
            params: list[Any] = []
            where = ""
            if project_root:
                where = "WHERE normpath(project_root)=?"
                params.append(os.path.normcase(str(Path(project_root).expanduser().resolve())))
            params.append(max(1, min(int(limit), 500)))
            rows = self._conn.execute(
                f"SELECT task_id,status,thread_id,project_root,payload_json,result_json,updated_at "
                f"FROM tasks {where} ORDER BY updated_at DESC LIMIT ?", params,
            ).fetchall()
        return [{"task_id": row[0], "status": row[1], "thread_id": row[2] or "",
                 "project_root": row[3] or "", "payload": json.loads(row[4]),
                 "result": json.loads(row[5]) if row[5] else None, "updated_at": row[6]} for row in rows]

    def list_task_events(self, task_id: str, limit: int = 500) -> list[dict[str, Any]]:
        with self._lock:
            rows = self._conn.execute(
                "SELECT event_index,payload_json,created_at FROM task_events "
                "WHERE task_id=? ORDER BY event_index LIMIT ?",
                (task_id, max(1, min(int(limit), 2000))),
            ).fetchall()
        return [{"index": row[0], **json.loads(row[1]), "created_at": row[2]} for row in rows]

    def task_activity_events(self, thread_id: str, project_root: str, task_id: str, *,
                             event_limit: int = 25, before_index: int | None = None) -> dict[str, Any] | None:
        """Page backward through one task's saved events without leaving its project or conversation."""
        if not project_root:
            raise ValueError("A project folder is required for task activity.")
        if before_index is not None and (type(before_index) is not int or before_index < 1):
            raise ValueError("Activity event cursor must be a positive integer.")
        event_limit = max(1, min(int(event_limit), 50))
        with self._lock:
            thread = self._conn.execute("SELECT project_root FROM threads WHERE thread_id=?", (thread_id,)).fetchone()
            if thread is None:
                return None
            root = thread[0]
            if os.path.normcase(str(Path(project_root).expanduser().resolve())) != os.path.normcase(str(Path(root).resolve())):
                raise ValueError("This thread is bound to a different project folder.")
            task = self._conn.execute("SELECT project_root FROM tasks WHERE thread_id=? AND task_id=?",
                                      (thread_id, task_id)).fetchone()
            if task is None:
                return None
            if before_index is not None and not self._conn.execute(
                "SELECT 1 FROM task_events WHERE task_id=? AND event_index=?", (task_id, before_index),
            ).fetchone():
                raise ValueError("Activity event cursor does not belong to this task.")
            rows = self._conn.execute(
                "SELECT event_index,CASE WHEN length(CAST(payload_json AS BLOB)) <= 49152 THEN payload_json ELSE NULL END,created_at "
                "FROM task_events WHERE task_id=? AND (? IS NULL OR event_index < ?) ORDER BY event_index DESC LIMIT ?",
                (task_id, before_index, before_index, event_limit + 1),
            ).fetchall()
            response: dict[str, Any] = {"thread_id": thread_id, "project_root": root, "task_id": task_id,
                                        "task_project_root": task[0] or root,
                                        "events": [], "next_before_index": None}
            # Reserve room for the cursor and JSON delimiters even with multi-byte text.
            max_bytes = 239_900
            if len(json.dumps(response, ensure_ascii=False).encode("utf-8")) > max_bytes:
                raise ValueError("Activity request identifiers exceed the response limit.")
            has_more = len(rows) > event_limit
            for row in rows[:event_limit]:
                event = _activity_event_summary(row)
                size = len(json.dumps(response, ensure_ascii=False).encode("utf-8"))
                size += len(json.dumps(event, ensure_ascii=False).encode("utf-8")) + 2
                if size > max_bytes:
                    if response["events"]:
                        has_more = True
                        break
                    # Preserve the event index and make forward progress even for an oversized first event.
                    event = {"index": row[0], "kind": "event", "text": "Activity details exceed the display limit.",
                             "model": "", "data": {}, "created_at": row[2], "truncated": True}
                    if len(json.dumps({**response, "events": [event]}, ensure_ascii=False).encode("utf-8")) > max_bytes:
                        raise ValueError("Activity request identifiers exceed the response limit.")
                response["events"].append(event)
            if has_more and response["events"]:
                response["next_before_index"] = response["events"][-1]["index"]
            response["events"].reverse()
            return response

    def thread_activity(self, thread_id: str, project_root: str = "", *, task_limit: int = 25,
                        event_limit: int = 25, before_task_id: str = "") -> dict[str, Any] | None:
        """Return a bounded, ordered activity summary from the authoritative task store."""
        task_limit = max(1, min(int(task_limit), 50))
        event_limit = max(1, min(int(event_limit), 50))
        max_response_bytes = 240_000
        with self._lock:
            thread = self._conn.execute(
                "SELECT project_root FROM threads WHERE thread_id=?", (thread_id,),
            ).fetchone()
            if thread is None:
                return None
            root = thread[0]
            if project_root and os.path.normcase(str(Path(project_root).expanduser().resolve())) != os.path.normcase(str(Path(root).resolve())):
                raise ValueError("This thread is bound to a different project folder.")
            anchor = None
            if before_task_id:
                anchor = self._conn.execute(
                    "SELECT rowid FROM tasks WHERE thread_id=? AND task_id=?", (thread_id, before_task_id),
                ).fetchone()
                if anchor is None:
                    raise ValueError("Activity cursor does not belong to this conversation.")
            task_rows = self._conn.execute(
                "SELECT task_id,status,updated_at,CASE WHEN length(CAST(result_json AS BLOB)) <= 65536 "
                "THEN result_json ELSE NULL END, result_json IS NOT NULL AND length(CAST(result_json AS BLOB)) > 65536 "
                ",project_root FROM tasks WHERE thread_id=? AND (? IS NULL OR rowid < ?) ORDER BY rowid DESC LIMIT ?",
                (thread_id, anchor[0] if anchor else None, anchor[0] if anchor else None, task_limit + 1),
            ).fetchall()
            response: dict[str, Any] = {"thread_id": thread_id, "project_root": root, "tasks": [],
                                        "truncated": len(task_rows) > task_limit, "next_before_task_id": ""}
            for task_id, status, updated_at, result_json, result_oversized, task_root in task_rows[:task_limit]:
                turn = self._conn.execute(
                    "SELECT substr(text,1,200) FROM thread_turns WHERE thread_id=? AND task_id=? AND role='user' LIMIT 1",
                    (thread_id, task_id),
                ).fetchone()
                task: dict[str, Any] = {"task_id": task_id, "status": status, "updated_at": updated_at,
                                        "project_root": task_root or root,
                                        "prompt": turn[0] if turn else "", "events": [],
                                        "events_truncated": False, "result": None}
                if result_json:
                    result = json.loads(result_json)
                    if isinstance(result, dict):
                        files = result.get("changed_files", [])
                        checks = result.get("checks", [])
                        task["result"] = {
                            "status": str(result.get("status", ""))[:120],
                            "changed_files": [str(path)[:512] for path in files[:50]] if isinstance(files, list) else [],
                            "checks": [{key: str(check.get(key, ""))[:1000] for key in ("status", "reason", "output", "error")
                                        if key in check} if isinstance(check, dict) else str(check)[:1000]
                                       for check in checks[:20]] if isinstance(checks, list) else [],
                        }
                elif result_oversized:
                    task["result"] = {"truncated": True}
                event_rows = self._conn.execute(
                    "SELECT event_index,CASE WHEN length(CAST(payload_json AS BLOB)) <= 49152 THEN payload_json ELSE NULL END,created_at "
                    "FROM task_events WHERE task_id=? ORDER BY event_index DESC LIMIT ?", (task_id, event_limit + 1),
                ).fetchall()
                task["events_truncated"] = len(event_rows) > event_limit
                task["events"] = [_activity_event_summary(row) for row in reversed(event_rows[:event_limit])]
                candidate_size = len(json.dumps(task, ensure_ascii=False).encode("utf-8"))
                current_size = len(json.dumps(response, ensure_ascii=False).encode("utf-8"))
                if current_size + candidate_size + 2 > max_response_bytes:
                    if response["tasks"]:
                        response["truncated"] = True
                        break
                    # Even a single enormous summary must advance the cursor.
                    task["events"] = []
                    task["events_truncated"] = True
                    task["result"] = {"truncated": True}
                    task["summary_truncated"] = True
                response["tasks"].append(task)
            if response["truncated"] and response["tasks"]:
                response["next_before_task_id"] = response["tasks"][-1]["task_id"]
            response["tasks"].reverse()
            return response

    def request_cancel(self, task_id: str) -> None:
        with self._lock:
            self._conn.execute(
                "UPDATE tasks SET status='cancel_requested', updated_at=? WHERE task_id=? AND status='running'",
                (time.time(), task_id),
            )
            self._conn.commit()

    def reconcile_inflight_tasks(self) -> int:
        message = "Task was interrupted when the unified runtime restarted."
        with self._lock:
            rows = self._conn.execute(
                "SELECT task_id,thread_id FROM tasks WHERE status IN ('running','cancel_requested')"
            ).fetchall()
            for task_id, thread_id in rows:
                self._conn.execute("UPDATE tasks SET status='interrupted', result_json=?, updated_at=? WHERE task_id=?",
                                   (json.dumps({"error": message}), time.time(), task_id))
                if thread_id:
                    self._conn.execute(
                        "INSERT OR IGNORE INTO thread_turns(thread_id,task_id,role,model,text,created_at) VALUES(?,?,?,?,?,?)",
                        (thread_id, task_id, "error", "", message, time.time()),
                    )
            self._conn.commit()
        return len(rows)

    def close(self) -> None:
        try:
            self._conn.close()
        finally:
            self._owner_file.close()
