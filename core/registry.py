"""
ToolRegistry: Index and manage thousands of scripts with SQLite FTS5 search.
Supports Windows, Linux, and Cross-OS tools.
"""
import importlib.util
import json
import logging
import sqlite3
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional

from core.paths import DualPath

logger = logging.getLogger("aidualos.registry")


class ToolRegistry:
    def __init__(self, db_path: Path | None = None):
        self.storage_dir = db_path.parent if db_path else DualPath.get_storage_root()
        self.db_path = db_path or self.storage_dir / "tool_registry.db"
        self.tools_root = DualPath.get_workspace_root() / "tools"
        if db_path is None:
            self.tools_root.mkdir(parents=True, exist_ok=True)
        self.storage_dir.mkdir(parents=True, exist_ok=True)
        self._init_db()

    def _init_db(self):
        with sqlite3.connect(self.db_path) as conn:
            conn.execute("""
                CREATE TABLE IF NOT EXISTS tools (
                    name TEXT PRIMARY KEY,
                    category TEXT NOT NULL,
                    description TEXT NOT NULL,
                    os_compatibility TEXT NOT NULL, -- 'windows', 'linux', 'both'
                    risk_level TEXT NOT NULL,       -- 'safe', 'moderate', 'critical'
                    entrypoint TEXT NOT NULL,
                    parameters_json TEXT,
                    tags TEXT
                )
            """)
            # Create FTS5 virtual table for lightning-fast semantic/keyword search
            conn.execute("""
                CREATE VIRTUAL TABLE IF NOT EXISTS tools_fts USING fts5(
                    name,
                    category,
                    description,
                    tags,
                    content='tools',
                    content_rowid='rowid'
                )
            """)
            # Triggers to keep FTS in sync
            conn.executescript("""
                CREATE TRIGGER IF NOT EXISTS tools_ai AFTER INSERT ON tools BEGIN
                  INSERT INTO tools_fts(rowid, name, category, description, tags)
                  VALUES (new.rowid, new.name, new.category, new.description, new.tags);
                END;
                CREATE TRIGGER IF NOT EXISTS tools_ad AFTER DELETE ON tools BEGIN
                  INSERT INTO tools_fts(tools_fts, rowid, name, category, description, tags)
                  VALUES('delete', old.rowid, old.name, old.category, old.description, old.tags);
                END;
                CREATE TRIGGER IF NOT EXISTS tools_au AFTER UPDATE ON tools BEGIN
                  INSERT INTO tools_fts(tools_fts, rowid, name, category, description, tags)
                  VALUES('delete', old.rowid, old.name, old.category, old.description, old.tags);
                  INSERT INTO tools_fts(rowid, name, category, description, tags)
                  VALUES (new.rowid, new.name, new.category, new.description, new.tags);
                END;
            """)
            if "plugin_manifest" not in {row[1] for row in conn.execute("PRAGMA table_info(tools)")}:
                conn.execute("ALTER TABLE tools ADD COLUMN plugin_manifest TEXT")
            conn.execute("""
                CREATE TABLE IF NOT EXISTS plugin_runs (
                    id INTEGER PRIMARY KEY, name TEXT NOT NULL, version TEXT NOT NULL,
                    recorded_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP, ok INTEGER NOT NULL, elapsed_ms REAL NOT NULL,
                    revision TEXT NOT NULL DEFAULT ''
                )
            """)
            if "revision" not in {row[1] for row in conn.execute("PRAGMA table_info(plugin_runs)")}:
                conn.execute("ALTER TABLE plugin_runs ADD COLUMN revision TEXT NOT NULL DEFAULT ''")

    def register(
        self,
        name: str,
        category: str,
        description: str,
        entrypoint: str,
        os_compatibility: str = "both",
        risk_level: str = "safe",
        parameters: Optional[Dict[str, Any]] = None,
        tags: Optional[List[str]] = None
    ):
        params_json = json.dumps(parameters or {}, ensure_ascii=False)
        tags_str = " ".join(tags or [])

        with sqlite3.connect(self.db_path) as conn:
            conn.execute("""
                INSERT INTO tools (
                    name, category, description, os_compatibility, risk_level,
                    entrypoint, parameters_json, tags
                ) VALUES (?, ?, ?, ?, ?, ?, ?, ?)
                ON CONFLICT(name) DO UPDATE SET category=excluded.category, description=excluded.description,
                    os_compatibility=excluded.os_compatibility, risk_level=excluded.risk_level,
                    entrypoint=excluded.entrypoint, parameters_json=excluded.parameters_json, tags=excluded.tags
                    WHERE tools.plugin_manifest IS NULL
            """, (name, category, description, os_compatibility, risk_level, entrypoint, params_json, tags_str))
        logger.info(f"Registered tool: {name}")

    def save_plugin(self, manifest: dict) -> None:
        from aios.store import Invalid

        with sqlite3.connect(self.db_path) as conn:
            cursor = conn.execute("""
                INSERT INTO tools (name, category, description, os_compatibility, risk_level,
                                   entrypoint, parameters_json, tags, plugin_manifest)
                VALUES (?, 'plugin', ?, 'both', ?, ?, ?, ?, ?)
                ON CONFLICT(name) DO UPDATE SET description=excluded.description, risk_level=excluded.risk_level,
                    entrypoint=excluded.entrypoint, parameters_json=excluded.parameters_json,
                    tags=excluded.tags, plugin_manifest=excluded.plugin_manifest
                    WHERE tools.plugin_manifest IS NOT NULL
            """, (manifest["id"], manifest["description"], "moderate" if manifest["permissions"] else "safe",
                  manifest["entrypoint"], json.dumps(manifest["input_schema"]), " ".join(manifest["keywords"]),
                  json.dumps(manifest, ensure_ascii=False)))
            if not cursor.rowcount:
                raise Invalid("This identifier already belongs to a registered tool.")

    def plugins(self) -> list[dict]:
        with sqlite3.connect(self.db_path) as conn:
            return [json.loads(row[0]) for row in conn.execute(
                "SELECT plugin_manifest FROM tools WHERE plugin_manifest IS NOT NULL ORDER BY name")]

    def remove_plugin(self, name: str) -> bool:
        with sqlite3.connect(self.db_path) as conn:
            return bool(conn.execute("DELETE FROM tools WHERE name=? AND plugin_manifest IS NOT NULL", (name,)).rowcount)

    def record_plugin_run(self, name: str, version: str, revision: str, ok: bool, elapsed_ms: float) -> None:
        with sqlite3.connect(self.db_path) as conn:
            conn.execute("INSERT INTO plugin_runs (name, version, revision, ok, elapsed_ms) VALUES (?, ?, ?, ?, ?)",
                         (name, version, revision, ok, elapsed_ms))
            conn.execute("""
                DELETE FROM plugin_runs WHERE name=? AND id NOT IN (
                    SELECT id FROM plugin_runs WHERE name=? ORDER BY id DESC LIMIT 100
                )
            """, (name, name))

    def plugin_history(self, name: str) -> list[dict]:
        with sqlite3.connect(self.db_path) as conn:
            conn.row_factory = sqlite3.Row
            return [dict(row) for row in conn.execute("""
                SELECT version, recorded_at, ok, elapsed_ms, revision FROM plugin_runs WHERE name=? ORDER BY id DESC LIMIT 10
            """, (name,))]

    def get_tool(self, name: str) -> Optional[Dict[str, Any]]:
        with sqlite3.connect(self.db_path) as conn:
            conn.row_factory = sqlite3.Row
            row = conn.execute("SELECT * FROM tools WHERE name = ? AND plugin_manifest IS NULL", (name,)).fetchone()
            if row:
                d = dict(row)
                d["parameters"] = json.loads(d["parameters_json"]) if d["parameters_json"] else {}
                return d
        return None

    def list_all(self) -> List[Dict[str, Any]]:
        with sqlite3.connect(self.db_path) as conn:
            conn.row_factory = sqlite3.Row
            rows = conn.execute("SELECT * FROM tools WHERE plugin_manifest IS NULL ORDER BY category, name").fetchall()
            return [dict(r) for r in rows]

    def search(self, query: str, limit: int = 10) -> List[Dict[str, Any]]:
        """
        Full-text search using SQLite FTS5 with fallback to LIKE.
        """
        clean_query = query.replace('"', '').replace("'", "").strip()
        if not clean_query:
            return self.list_all()[:limit]

        with sqlite3.connect(self.db_path) as conn:
            conn.row_factory = sqlite3.Row
            try:
                # Try FTS match
                fts_query = f"{clean_query}*"
                rows = conn.execute("""
                    SELECT t.* FROM tools t
                    JOIN tools_fts f ON t.rowid = f.rowid
                    WHERE tools_fts MATCH ? AND t.plugin_manifest IS NULL
                    ORDER BY rank
                    LIMIT ?
                """, (fts_query, limit)).fetchall()
                if rows:
                    return [dict(r) for r in rows]
            except Exception as e:
                logger.debug(f"FTS query fallback: {e}")

            # Fallback to LIKE
            like_pat = f"%{clean_query}%"
            rows = conn.execute("""
                SELECT * FROM tools
                WHERE plugin_manifest IS NULL AND (name LIKE ? OR description LIKE ? OR tags LIKE ?)
                LIMIT ?
            """, (like_pat, like_pat, like_pat, limit)).fetchall()
            return [dict(r) for r in rows]

    def scan_and_index(self):
        """Scans the tools directory for manifest*.json files or standalone tool scripts."""
        for manifest_path in self.tools_root.rglob("manifest*.json"):
            try:
                data = json.loads(manifest_path.read_text(encoding="utf-8"))
                items = data if isinstance(data, list) else [data]
                for item in items:
                    entrypoint = str(manifest_path.parent / item.get("entrypoint", "main.py"))
                    self.register(
                        name=item["name"],
                        category=item.get("category", "general"),
                        description=item.get("description", ""),
                        entrypoint=entrypoint,
                        os_compatibility=item.get("os_compatibility", "both"),
                        risk_level=item.get("risk_level", "safe"),
                        parameters=item.get("parameters"),
                        tags=item.get("tags")
                    )
            except Exception as e:
                logger.error(f"Failed to index {manifest_path}: {e}")
