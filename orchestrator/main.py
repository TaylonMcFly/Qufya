"""AiDualOS project coding service over the existing desktop and CLI IPC protocol."""

from __future__ import annotations

import argparse
import asyncio
import hashlib
import json
import logging
import os
import re
import threading
import time
from orchestrator.settings import read_settings
import uuid
from pathlib import Path
from typing import Any

from orchestrator.agents.project_coding import (
    PROJECT_TOOLS,
    apply_coder_operations,
    prepare_coder_operations,
    run_coding_agent,
    verify_project_tests,
)
from orchestrator.checkpoint_store import TaskCheckpointStore
from orchestrator.gguf_model import GgufModel, select_profile
from orchestrator.ipc_bridge import (
    FLAG_REQ,
    FLAG_RESP,
    FLAG_STREAM_DATA,
    FLAG_STREAM_END,
    FLAG_WINDOW_UPDATE,
    Envelope,
    FramedTransport,
    IpcServer,
)

log = logging.getLogger(__name__)
PLATFORM = "windows" if os.name == "nt" else "linux"

def redact(text: str) -> str:
    text = re.sub(
        r"(?i)(\b(?:api[_-]?key|access[_-]?token|refresh[_-]?token|client[_-]?secret|password|passwd|secret)\b[\x22\x27]?\s*[:=]\s*[\x22\x27]?)[^\s,;\x22\x27]+",
        r"\1[REDACTED]",
        text,
    )
    text = re.sub(r"\b(?:AIza|gh[pousr]_|glpat-)[A-Za-z0-9_-]{20,}", "[REDACTED_CREDENTIAL]", text)
    return re.sub(
        r"-----BEGIN [A-Z ]*PRIVATE KEY-----.*?-----END [A-Z ]*PRIVATE KEY-----",
        "[REDACTED_PRIVATE_KEY]", text, flags=re.DOTALL,
    )


def project_directory(value: Any) -> Path:
    if not isinstance(value, str) or not value.strip() or not Path(value).is_absolute():
        raise ValueError("An absolute project directory is required.")
    root = Path(value).resolve(strict=True)
    if not root.is_dir():
        raise ValueError("Project directory does not exist.")
    return root


def display_text(result: dict) -> str:
    summary = result["summary"][:4000]
    diff = result.get("diff", "")
    if diff:
        summary += "\n\n" + fenced("diff", diff)
    check = next((item for item in result.get("checks", []) if isinstance(item, dict)), None)
    if check:
        summary += f"\n\nTests: {check['status']}"
        reason = check.get("reason") or check.get("error")
        if reason:
            summary += f" — {reason}"
        if check.get("output"):
            summary += "\n\n" + fenced("text", check["output"])
    return summary


def fenced(language: str, text: str) -> str:
    marker = "`" * max(3, max((len(run) for run in re.findall(r"`+", text)), default=0) + 1)
    return f"{marker}{language}\n{text.rstrip()}\n{marker}"


def supplied_history(value: Any) -> list[dict[str, str]]:
    if not isinstance(value, list) or len(value) > 300:
        raise ValueError("history must be a JSON array of at most 300 turns.")
    turns = []
    for turn in value:
        if not isinstance(turn, dict) or turn.get("role") not in ("user", "assistant", "error"):
            raise ValueError("Each history turn must have a user, assistant, or error role.")
        content = turn.get("content")
        task_id = turn.get("task_id", "")
        if not isinstance(content, str) or len(content) > 200_000:
            raise ValueError("Each history turn needs a content string of at most 200000 characters.")
        if not isinstance(task_id, str) or len(task_id) > 128:
            raise ValueError("History task IDs must be strings of at most 128 characters.")
        if content.strip():
            turns.append({"role": turn["role"], "text": redact(content), "task_id": task_id})
    return turns


def history_continuation(saved: list[dict], supplied: list[dict]) -> list[dict]:
    if not saved:
        return supplied
    known_ids = {turn["task_id"] for turn in saved}

    def matches(stored: dict, incoming: dict) -> bool:
        if stored["role"] != incoming["role"]:
            return False
        if incoming["task_id"] in known_ids:
            return stored["task_id"] == incoming["task_id"]
        return stored["text"] == incoming["text"]

    # Find the longest overlap with the saved tail; a stale snapshot cannot replace saved turns.
    for length in range(min(len(supplied), len(saved)), 0, -1):
        saved_tail = saved[-length:]
        for end in range(len(supplied), length - 1, -1):
            if all(matches(stored, incoming) for stored, incoming in zip(saved_tail, supplied[end-length:end])):
                tail = supplied[end:]
                return tail if all(turn["task_id"] not in known_ids for turn in tail) else []
    return []


class OrchestratorService:
    def __init__(self, config_path: Path):
        self.config_path = config_path.resolve()
        self.revision = 0
        self.config_sha = ""
        config = self.load_config()
        paths = config["paths"][PLATFORM]
        self.endpoint = paths["ipc_orchestrator"]
        if os.name == "nt" and not self.endpoint.casefold().startswith("\\\\.\\pipe\\"):
            raise ValueError("The Windows orchestrator endpoint must use a local named pipe.")
        workspace = Path(paths["workspace_root"]).resolve() if paths.get("workspace_root") else self.config_path.parent
        self.state = workspace / "var" / "state"
        self.store = TaskCheckpointStore(self.state / "tasks.db")
        self.server = IpcServer(self.endpoint, self.handle_client)
        self.active: dict[str, GgufModel] = {}
        self.epoch = int(time.time())

    def load_config(self) -> dict:
        raw, config = read_settings(self.config_path)
        checksum = hashlib.sha256(raw).hexdigest()
        if checksum != self.config_sha:
            self.revision += 1
            self.config_sha = checksum
        return config

    def dispatch(self, action: str, req: dict) -> dict:
        thread_id = str(req.get("thread_id", ""))
        task_id = str(req.get("task_id", ""))
        root = str(req.get("project_root", ""))
        limit = int(req.get("limit", 100))
        if action == "project_tools":
            return {"version": 1, "tools": sorted(PROJECT_TOOLS)}
        if action == "agent_cancel":
            agent = self.active.get(task_id)
            if agent:
                agent.cancel()
                self.store.request_cancel(task_id)
            return {"task_id": task_id, "cancel_requested": agent is not None}
        if action == "thread_list":
            return {"threads": self.store.list_threads(root, limit)}
        if action == "thread_load":
            thread = self.store.load_thread(thread_id, limit)
            if thread is None:
                raise ValueError("Conversation not found.")
            return thread
        if action == "thread_restore":
            root = str(project_directory(root))
            existing = self.store.load_thread(thread_id, 1)
            self.store.ensure_thread(thread_id, root, str(req.get("title", "")))
            if existing is None:
                turns = req.get("turns", [])
                for index, turn in enumerate(turns[:300]):
                    if not isinstance(turn, dict):
                        continue
                    role = turn.get("role")
                    role = "assistant" if role == "ai" else role
                    if role in ("user", "assistant", "error") and turn.get("text"):
                        self.store.append_turn(thread_id, f"restore-{thread_id}-{index}", role,
                                               redact(str(turn["text"])), str(turn.get("model", "")))
            return self.store.load_thread(thread_id, 300) or {}
        if action == "task_list":
            return {"tasks": self.store.list_tasks(root, limit)}
        if action == "task_load":
            task = self.store.get_task(task_id)
            if task is None:
                raise ValueError("Task not found.")
            return {**task, "events": self.store.list_task_events(task_id, limit)}
        if action == "thread_activity":
            activity = self.store.thread_activity(thread_id, root, task_limit=int(req.get("task_limit", 25)),
                                                  event_limit=int(req.get("event_limit", 25)),
                                                  before_task_id=str(req.get("before_task_id", "")))
            if activity is None:
                raise ValueError("Conversation not found.")
            return activity
        if action == "task_activity_events":
            events = self.store.task_activity_events(thread_id, root, task_id, event_limit=int(req.get("event_limit", 25)),
                                                    before_index=req.get("before_index"))
            if events is None:
                raise ValueError("Task not found in this conversation.")
            return events
        raise ValueError(f"Unsupported coding runtime action: {action}.")

    async def handle_client(self, transport: FramedTransport) -> None:
        while True:
            try:
                stream_id, flags, request = await transport.recv_envelope()
            except (EOFError, OSError, ValueError, IndexError):
                return
            if flags & FLAG_WINDOW_UPDATE:
                continue
            if not flags & FLAG_REQ:
                return
            reply = Envelope(seq=request.seq, session_epoch=self.epoch, action=request.action)
            try:
                if request.kind == "hello":
                    reply.kind = "hello_ack"
                    reply.hello_ack = {"session_epoch": self.epoch, "config_rev": self.revision,
                                       "config_sha256": self.config_sha, "os_platform": PLATFORM}
                elif request.kind == "ping":
                    reply.kind = "pong"
                    reply.pong_ms = request.ping_ms
                    reply.pong_epoch = self.epoch
                else:
                    body = json.loads(request.raw_json or "{}")
                    if not isinstance(body, dict):
                        raise ValueError("The request must be a JSON object.")
                    if request.action == "agent_chat_scoped" and "enabled_tools" not in body:
                        raise ValueError("A scoped task requires an explicit tool selection.")
                    if request.action in {"agent_chat", "agent_chat_scoped"}:
                        await self.stream_chat(transport, stream_id, request, body)
                        continue
                    reply.kind = "method"
                    reply.raw_json = json.dumps(self.dispatch(request.action, body), ensure_ascii=False)
            except EOFError:
                return
            except (ValueError, OSError, TypeError, RuntimeError) as error:
                reply.kind = "error"
                reply.error = {"code": "REQUEST_FAILED", "message": redact(str(error)), "retryable": False}
            try:
                await transport.send_envelope(reply, stream_id, FLAG_RESP)
            except (EOFError, OSError):
                return
            except ValueError:
                reply.kind = "error"
                reply.raw_json = ""
                reply.error = {"code": "RESPONSE_TOO_LARGE", "message": "Request fewer records.", "retryable": True}
                try:
                    await transport.send_envelope(reply, stream_id, FLAG_RESP)
                except (EOFError, OSError):
                    return

    async def stream_chat(self, transport: FramedTransport, stream_id: int, request: Envelope, body: dict) -> None:
        root = project_directory(body.get("project_root"))
        thread_id = str(body.get("thread_id", ""))
        prompt = body.get("prompt", "")
        if not isinstance(prompt, str) or not prompt.strip() or len(prompt) > 12_000:
            raise ValueError("The coding request must contain between 1 and 12000 characters.")
        prompt = redact(prompt.strip())
        for key in ("allow_test", "allow_write"):
            if key in body and type(body[key]) is not bool:
                raise ValueError(f"{key} must be a JSON boolean.")
        if "enabled_tools" in body:
            selection = body["enabled_tools"]
            if not isinstance(selection, list) or any(
                not isinstance(tool, str) or tool not in PROJECT_TOOLS for tool in selection
            ):
                raise ValueError("enabled_tools must be a JSON array of supported project tool names.")
            tools = set(selection)
        else:
            tools = set(PROJECT_TOOLS)
        if not body.get("allow_write", False):
            tools.difference_update({"create_file", "edit_file"})
        if "read_file" not in tools:
            tools.discard("edit_file")
        if not body.get("allow_test", False):
            tools.discard("run_tests")
        system_message = body.get("system_message", "")
        if not isinstance(system_message, str) or len(system_message) > 12_000:
            raise ValueError("system_message must be a JSON string of at most 12000 characters.")
        system_message = redact(system_message.strip())
        client_history = supplied_history(body.get("history", []))
        idem = str(body.get("request_id") or request.idempotency_key or uuid.uuid4().hex)
        if len(idem) > 128:
            raise ValueError("The request ID is too long.")
        task_id = uuid.uuid4().hex
        model_name = ""
        revision = self.revision

        async def send(kind: str, text: str, *, final: bool = False, data: dict | None = None) -> None:
            envelope = Envelope(seq=request.seq, session_epoch=self.epoch, kind="method", action="agent_chunk")
            envelope.raw_json = json.dumps({
                "task_id": task_id, "kind": kind, "text": text, "model_used": model_name,
                "is_final": final, "config_rev": revision, "thread_id": thread_id,
                "effort": str(body.get("effort", "high")), "project_root": str(root), "data": data or {},
            }, ensure_ascii=False)
            await transport.send_envelope(envelope, stream_id, FLAG_STREAM_END if final else FLAG_STREAM_DATA)

        previous = self.store.get_by_idempotency(idem)
        if previous:
            if (previous["thread_id"] != thread_id
                    or os.path.normcase(previous["project_root"]) != os.path.normcase(str(root))):
                raise ValueError("The request ID belongs to another project session.")
            task_id = previous["task_id"]
            result = previous["result"]
            if result and "text" in result:
                model_name = result.get("model", "")
                kind = result.get("kind", "done")
                await send(kind, result["text"], final=True, data=result)
            else:
                await send("error", "This request is already known. Send a new request to continue.", final=True)
            return

        config = self.load_config()
        revision = self.revision
        override = body.get("model_override", "")
        if not isinstance(override, str):
            raise ValueError("model_override must be the ID of a GGUF profile.")
        profile_id = override or self.store.model_profile(thread_id)
        profile = select_profile(config, PLATFORM, profile_id)
        cancelled = threading.Event()
        model = GgufModel(profile, cancelled, asyncio.get_running_loop())
        model_name = model.name
        self.store.ensure_thread(thread_id, str(root), prompt.splitlines()[0][:120])
        thread = self.store.load_thread(thread_id, 500 if client_history else 6)
        history = (thread or {}).get("turns", [])
        if client_history:
            for index, turn in enumerate(history_continuation(history, client_history)):
                self.store.append_turn(thread_id, f"history-{task_id}-{index}", turn["role"], turn["text"])
                history.append(turn)
        history = history[-6:]
        context = "\n".join(f"{turn['role']}: {turn['text'].split(chr(10) * 2)[0][:300]}" for turn in history)
        payload = {"prompt": prompt, "model_profile_id": profile_id,
                   "allow_write": body.get("allow_write", False), "allow_test": body.get("allow_test", False)}
        if "enabled_tools" in body:
            payload["enabled_tools"] = sorted(tools)
        if system_message:
            payload["system_message"] = system_message
        self.store.upsert_task(task_id, idem, "running", payload, thread_id=thread_id,
                               project_root=str(root), turn=("user", prompt, ""))
        self.active[task_id] = model
        output = self.state / "coding" / task_id
        loop = asyncio.get_running_loop()
        events: asyncio.Queue[tuple[str, str, dict] | None] = asyncio.Queue()

        def publish(kind: str, text: str, data: dict) -> None:
            loop.call_soon_threadsafe(events.put_nowait, (kind, text, data))

        def on_event(event: dict) -> None:
            if event["type"] == "action":
                arguments = event["request"]
                action = arguments.get("action", "unknown")
                detail = arguments.get("path") or arguments.get("query") or ""
                publish("tool_call", f"{action} {detail}"[:1000].strip(),
                        {"step": event["step"], "action": action, "arguments": arguments})
            elif event["type"] == "observation":
                observation = event["result"]
                text = observation.get("error") or json.dumps(observation, ensure_ascii=False)
                publish("tool_result", text[:1000], {"step": event["step"], "action": event["action"]})

        def verify(project: Path, changed: list[str]) -> dict:
            if "run_tests" not in tools:
                return {"status": "skipped", "reason": "Testing was not authorized for this turn."}
            publish("tool_call", "Run project pytest.", {"action": "verify"})
            check = verify_project_tests(project, changed, config, redact, cancelled)
            publish("tool_result", f"Tests: {check['status']}", {"action": "verify"})
            return check

        def run() -> dict:
            settings = config.setdefault("coding_agent", {})
            settings["observation_chars"] = min(5500, max(700, model.context))
            try:
                return run_coding_agent(
                    config=config, task=prompt, project_root=root, context=context[-1500:], output_dir=output,
                    model_chain=[profile_id], system_message=system_message, enabled_tools=tools,
                    prepare_patch=prepare_coder_operations,
                    apply_patch=apply_coder_operations, redact=redact, request=model.request, verify_patch=verify,
                    stage=lambda name: publish("interim_status", "Applying validated patch.", {}) if name == "api_agent_apply" else None,
                    event_callback=on_event, cancel_event=cancelled,
                )
            except Exception as error:
                return {"status": "cancelled" if isinstance(error, InterruptedError) else "failed",
                        "summary": redact(str(error)), "changed_files": []}
            finally:
                loop.call_soon_threadsafe(events.put_nowait, None)

        worker = asyncio.create_task(asyncio.to_thread(run))
        connected = True
        try:
            await send("task_started", "", data={"model_profile_id": profile_id})
            while (event := await events.get()) is not None:
                kind, text, data = event
                self.store.append_event(task_id, {"kind": kind, "text": text, "model": model_name, "data": data})
                # Stream progress metadata and keep the full structured observation in the journal.
                visible = {key: value for key, value in data.items() if key != "arguments"}
                await send(kind, text, data=visible)
        except (EOFError, OSError, ValueError, asyncio.CancelledError):
            connected = False
            model.cancel()
        finally:
            result = await worker
            self.active.pop(task_id, None)
            if result["changed_files"]:
                try:
                    diff = (output / "changes.diff").read_text(encoding="utf-8")
                    result["diff"] = diff[:16_000] + ("\n[Diff truncated.]" if len(diff) > 16_000 else "")
                except OSError:
                    result["summary"] += "\nThe patch was applied, but its saved diff could not be read."
            result["summary"] = redact(result["summary"])
            result["text"] = display_text(result)
            result["model"] = model_name
            result["kind"] = "error" if result["status"] in {"failed", "verification_failed", "cancelled", "cancelled_after_apply"} else "done"
            role = "assistant" if result["kind"] == "done" or result["changed_files"] else "error"
            self.store.upsert_task(task_id, idem, result["status"], payload, result, thread_id=thread_id,
                                   project_root=str(root), turn=(role, result["text"], model_name))
        if connected:
            try:
                await send(result["kind"], result["text"], final=True, data=result)
            except (EOFError, OSError):
                pass

    async def serve(self) -> None:
        try:
            await self.server.serve_forever()
        finally:
            for model in self.active.values():
                model.cancel()
            self.server.stop()
            await self.server.drain_clients()
            self.store.close()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, default=Path("config.toml"))
    args = parser.parse_args()
    logging.basicConfig(level=logging.INFO)
    try:
        service = OrchestratorService(args.config)
        asyncio.run(service.serve())
    except KeyboardInterrupt:
        return
    except (OSError, ValueError, KeyError, RuntimeError) as error:
        parser.exit(1, f"AiDualOS orchestrator: {error}\n")


if __name__ == "__main__":
    main()
