"""
TaskManager: Process lifecycle tracking, process tree management,
and robust cancellation (by ID, all active, or time window).
"""
import json
import logging
import os
import signal
import sqlite3
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Dict, List, Optional

from core.paths import DualPath

logger = logging.getLogger("aidualos.task_manager")


class TaskManager:
    def __init__(self):
        self.storage_dir = DualPath.get_storage_root()
        self.db_path = self.storage_dir / "tasks.db"
        self.logs_dir = self.storage_dir / "logs"
        self.logs_dir.mkdir(parents=True, exist_ok=True)
        self._init_db()

    def _init_db(self):
        with sqlite3.connect(self.db_path) as conn:
            conn.execute("""
                CREATE TABLE IF NOT EXISTS tasks (
                    task_id TEXT PRIMARY KEY,
                    tool_name TEXT NOT NULL,
                    cmd TEXT NOT NULL,
                    args_json TEXT,
                    pid INTEGER,
                    os_name TEXT NOT NULL,
                    status TEXT NOT NULL, -- 'running', 'completed', 'failed', 'cancelled'
                    started_at REAL NOT NULL,
                    ended_at REAL,
                    exit_code INTEGER,
                    rollback_cmd TEXT,
                    log_file TEXT
                )
            """)
            conn.execute("CREATE INDEX IF NOT EXISTS idx_started_at ON tasks(started_at)")
            conn.execute("CREATE INDEX IF NOT EXISTS idx_status ON tasks(status)")

    def spawn(
        self,
        tool_name: str,
        cmd: List[str],
        args: Optional[Dict[str, Any]] = None,
        rollback_cmd: Optional[str] = None,
        background: bool = True
    ) -> Dict[str, Any]:
        """
        Spawns a command as a tracked background or foreground process.
        """
        task_id = f"task_{datetime.now(timezone.utc).strftime('%Y%m%d_%H%M%S')}_{os.getpid()}_{int(time.time()*1000)%1000}"
        log_file = self.logs_dir / f"{task_id}.log"
        now = time.time()
        current_os = DualPath.current_os()

        cmd_str = subprocess.list2cmdline(cmd) if current_os == "windows" else " ".join(cmd)
        args_json = json.dumps(args or {}, ensure_ascii=False)

        # Process creation flags for clean process group / tree isolation
        creation_kwargs = {}
        if current_os == "windows":
            # DETACHED_PROCESS (0x00000008) + CREATE_NEW_PROCESS_GROUP (0x00000200)
            # Ensures the process survives parent exit and runs as a true background daemon.
            DETACHED_PROCESS = 0x00000008
            CREATE_NEW_PROCESS_GROUP = 0x00000200
            creation_kwargs["creationflags"] = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP
        else:
            creation_kwargs["preexec_fn"] = os.setsid

        log_handle = open(log_file, "w", encoding="utf-8")

        proc = subprocess.Popen(
            cmd,
            stdout=log_handle,
            stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL,
            close_fds=(current_os != "windows"),
            **creation_kwargs
        )
        # Flush and close in parent so child owns the file stream cleanly
        log_handle.close()

        with sqlite3.connect(self.db_path) as conn:
            conn.execute("""
                INSERT INTO tasks (
                    task_id, tool_name, cmd, args_json, pid, os_name,
                    status, started_at, rollback_cmd, log_file
                ) VALUES (?, ?, ?, ?, ?, ?, 'running', ?, ?, ?)
            """, (task_id, tool_name, cmd_str, args_json, proc.pid, current_os, now, rollback_cmd, str(log_file)))

        logger.info(f"Spawned task {task_id} [{tool_name}] (PID: {proc.pid})")

        task_info = {
            "task_id": task_id,
            "tool_name": tool_name,
            "pid": proc.pid,
            "status": "running",
            "started_at": now,
            "log_file": str(log_file)
        }

        if not background:
            proc.wait()
            self._update_task_finish(task_id, proc.returncode)
            task_info["status"] = "completed" if proc.returncode == 0 else "failed"
            task_info["exit_code"] = proc.returncode

        return task_info

    def _is_pid_alive(self, pid: int) -> bool:
        if pid <= 0:
            return False
        if DualPath.current_os() == "windows":
            try:
                import ctypes
                kernel32 = ctypes.windll.kernel32
                # 0x1000 = PROCESS_QUERY_LIMITED_INFORMATION
                handle = kernel32.OpenProcess(0x1000, False, pid)
                if handle:
                    # Check exit code
                    exit_code = ctypes.c_ulong()
                    kernel32.GetExitCodeProcess(handle, ctypes.byref(exit_code))
                    kernel32.CloseHandle(handle)
                    # STILL_ACTIVE = 259
                    return exit_code.value == 259
                return False
            except Exception:
                return False
        else:
            try:
                os.kill(pid, 0)
                return True
            except OSError:
                return False

    def list_active(self) -> List[Dict[str, Any]]:
        """
        Returns list of currently running tasks, pruning dead ones in DB.
        """
        with sqlite3.connect(self.db_path) as conn:
            conn.row_factory = sqlite3.Row
            rows = conn.execute("SELECT * FROM tasks WHERE status = 'running'").fetchall()

        active = []
        for r in rows:
            task = dict(r)
            pid = task["pid"]
            if self._is_pid_alive(pid):
                task["elapsed_seconds"] = round(time.time() - task["started_at"], 1)
                active.append(task)
            else:
                # Process died outside task manager
                self._update_task_finish(task["task_id"], -1, status="completed")
        return active

    def _kill_process_tree(self, pid: int) -> bool:
        """Forcefully terminates a process and all its children."""
        if not self._is_pid_alive(pid):
            return True

        if DualPath.current_os() == "windows":
            try:
                subprocess.run(["taskkill", "/F", "/T", "/PID", str(pid)], capture_output=True, check=False)
            except Exception as e:
                logger.error(f"taskkill failed for PID {pid}: {e}")
        else:
            try:
                # Kill process group
                pgid = os.getpgid(pid)
                os.killpg(pgid, signal.SIGKILL)
            except Exception:
                try:
                    os.kill(pid, signal.SIGKILL)
                except Exception as e:
                    logger.error(f"kill failed for PID {pid}: {e}")

        time.sleep(0.1)
        return not self._is_pid_alive(pid)

    def cancel_task(self, task_id: str) -> bool:
        """Cancels a single task by its task_id."""
        with sqlite3.connect(self.db_path) as conn:
            conn.row_factory = sqlite3.Row
            row = conn.execute("SELECT * FROM tasks WHERE task_id = ?", (task_id,)).fetchone()

        if not row:
            logger.warning(f"Task {task_id} not found.")
            return False

        task = dict(row)
        pid = task["pid"]
        rollback_cmd = task.get("rollback_cmd")

        if task["status"] == "running":
            self._kill_process_tree(pid)
            self._update_task_finish(task_id, -9, status="cancelled")
            logger.info(f"Cancelled task {task_id} (PID {pid}).")

            if rollback_cmd:
                logger.info(f"Executing rollback command for {task_id}: {rollback_cmd}")
                try:
                    subprocess.run(rollback_cmd, shell=True, check=False)
                except Exception as e:
                    logger.error(f"Rollback command failed: {e}")

            return True
        return False

    def cancel_all(self) -> int:
        """Emergency stop: Cancels all currently active running tasks."""
        active = self.list_active()
        count = 0
        for task in active:
            if self.cancel_task(task["task_id"]):
                count += 1
        logger.info(f"Emergency cancel: stopped {count} tasks.")
        return count

    def cancel_time_range(self, minutes: float) -> int:
        """
        Cancels all tasks that were started within the last N minutes.
        """
        cutoff = time.time() - (minutes * 60.0)
        with sqlite3.connect(self.db_path) as conn:
            conn.row_factory = sqlite3.Row
            rows = conn.execute(
                "SELECT * FROM tasks WHERE started_at >= ? AND status = 'running'",
                (cutoff,)
            ).fetchall()

        count = 0
        for r in rows:
            if self.cancel_task(r["task_id"]):
                count += 1
        logger.info(f"Time-window cancel: stopped {count} tasks started in the last {minutes} minutes.")
        return count

    def _update_task_finish(self, task_id: str, exit_code: Optional[int], status: str = "completed"):
        with sqlite3.connect(self.db_path) as conn:
            conn.execute(
                "UPDATE tasks SET status = ?, ended_at = ?, exit_code = ? WHERE task_id = ?",
                (status, time.time(), exit_code, task_id)
            )

    def get_history(self, limit: int = 50) -> List[Dict[str, Any]]:
        with sqlite3.connect(self.db_path) as conn:
            conn.row_factory = sqlite3.Row
            rows = conn.execute(
                "SELECT * FROM tasks ORDER BY started_at DESC LIMIT ?", (limit,)
            ).fetchall()
        return [dict(r) for r in rows]
