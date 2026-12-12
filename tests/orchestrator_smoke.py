"""Exercise the framed project runtime with an isolated project and reusable HTTP fixture."""

from __future__ import annotations

import argparse
import asyncio
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import uuid
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO))

from orchestrator.ipc_bridge import Envelope, FLAG_STREAM_END, IpcServer, connect_ipc


class FixtureServer(ThreadingHTTPServer):
    model_id = "test-gguf"
    def __init__(self, endpoint, handler):
        super().__init__(endpoint, handler)
        self.entered_cancel = threading.Event()
        self.release_cancel = threading.Event()


class FixtureHandler(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def reply(self, data: dict, status: int = 200):
        content = json.dumps(data).encode("utf-8")
        try:
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(content)))
            self.end_headers()
            self.wfile.write(content)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass

    def do_GET(self):
        if self.path == "/v1/models":
            self.reply({"data": [{"id": self.server.model_id}]})
        else:
            self.reply({"error": "unknown path"}, 404)

    def do_POST(self):
        if self.path != "/v1/chat/completions":
            self.reply({"error": "unknown path"}, 404)
            return
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        schema = body["response_format"]["schema"]
        assert body["model"] == self.server.model_id
        system, user = body["messages"]
        allowed = schema["properties"]["action"]["enum"]
        if "read-only" in system["content"]:
            assert "patch" not in allowed and "patch" not in schema["properties"]
            assert "Example patch" not in system["content"] and "Example final answer" in system["content"]
        prompt, _, rest = user["content"].partition("\nWorkspace:")
        if "CANCEL_FIXTURE" in prompt:
            self.server.entered_cancel.set()
            self.server.release_cancel.wait(15)
        read_action = {"action": "read_file", "path": "invoice.py", "line_count": 20}
        if "TOOL_LOCKDOWN_FIXTURE" in prompt:
            assert allowed == ["finish"]
            assert set(schema["properties"]) == {"action", "answer"}
            assert "Honor the fixture guidance." in system["content"]
            for hidden in ("list_files", "search_text", "read_file", "Use patch", "pytest", "AGENTS-PRIVATE"):
                assert hidden not in system["content"] and hidden not in rest
            disabled = [
                {"action": "list_files"},
                {"action": "search_text", "query": "subtotal"},
                read_action,
                {"action": "run_tests"},
                {"action": "patch", "patch": {}},
            ]
            attempt = int(prompt.rsplit(maxsplit=1)[1])
            action = (disabled[attempt] if "Step 1/" in rest
                      else {"action": "finish", "answer": "No project tools authorized."})
        elif "CREATE_ONLY_FIXTURE" in prompt:
            assert allowed == ["patch", "finish"]
            item = schema["properties"]["patch"]["properties"]["changes"]["items"]
            assert item["properties"]["action"]["enum"] == ["create"]
            assert set(item["properties"]) == {"action", "path", "content"}
            assert "Use create" in system["content"] and "Use update" not in system["content"]
            assert "pytest" not in system["content"] and "AGENTS-PRIVATE" not in rest
            create = {"action": "create", "path": "new_label.txt", "content": "new label"}
            update = {"action": "update", "path": "invoice.py", "old_text": "subtotal - tax", "new_text": "0"}
            changes = [create, update] if "Step 1/" in rest else [create]
            action = {"action": "patch", "patch": {"summary": "Add a label", "changes": changes}}
        elif "EDIT_ONLY_FIXTURE" in prompt:
            assert allowed == ["read_file", "patch", "finish"]
            item = schema["properties"]["patch"]["properties"]["changes"]["items"]
            assert item["properties"]["action"]["enum"] == ["update"]
            assert set(item["properties"]) == {"action", "path", "old_text", "new_text"}
            assert "Use update" in system["content"] and "Use create" not in system["content"]
            assert "pytest" not in system["content"] and "AGENTS-PRIVATE" in rest
            if "Step 1/" in rest:
                action = read_action
            else:
                update = {"action": "update", "path": "invoice.py", "old_text": "subtotal - tax",
                          "new_text": "subtotal + tax"}
                create = {"action": "create", "path": "unexpected.txt", "content": "unexpected"}
                changes = [update, create] if "Step 2/" in rest else [update]
                action = {"action": "patch", "patch": {"summary": "Correct the invoice", "changes": changes}}
        elif "HISTORY_FIXTURE" in prompt:
            assert allowed == ["finish"]
            assert "assistant: Saved conversation context." in rest
            assert "assistant: New direct chat context." in rest
            assert "assistant: Conflicting older history." not in rest
            action = {"action": "finish", "answer": "Confirmed the direct chat context."}
        elif "Step 1/" in rest:
            action = read_action
        elif "CANCEL_FIXTURE" in prompt:
            action = {"action": "finish", "answer": "Cancellation fixture released."}
        elif "OPTIMIZE_READ_FIXTURE" in prompt and "Step 2/" in rest:
            assert "Do not request the same read again" in rest
            assert "read_file" in allowed
            action = read_action
        elif "OPTIMIZE_READ_FIXTURE" in prompt:
            assert "read_file" not in allowed
            action = {"action": "finish", "answer": "The repeated-read guard works."}
        elif "RESUME_FIXTURE" in prompt:
            assert "Correct the invoice total." in rest
            assert "return subtotal + tax" in rest
            if "Step 2/" in rest:
                action = {"action": "finish", "patch": {}}
            else:
                assert schema["required"] == ["action", "answer"] and allowed == ["finish"]
                action = {"action": "finish", "answer": "Confirmed the saved session and updated invoice."}
        elif "read-only access" in rest:
            action = {"action": "finish", "answer": "The edit requires permission."}
        else:
            assert "return subtotal - tax" in rest
            action = {
                "action": "patch",
                "patch": {"summary": "Correct the invoice total.", "changes": [{
                    "action": "update", "path": "invoice.py",
                    "old_text": "return subtotal - tax", "new_text": "return subtotal + tax",
                }]},
            }
        self.reply({"choices": [{"finish_reason": "stop", "message": {"content": json.dumps(action)}}]})


@contextmanager
def runtime(config: Path):
    env = os.environ.copy()
    process = subprocess.Popen(
        [sys.executable, "-B", "-m", "orchestrator.main", "--config", str(config)],
        cwd=REPO, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True,
    )
    try:
        yield
        assert process.poll() is None, process.stderr.read()
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait(10)
        process.stderr.close()


async def request(endpoint: str, action: str, data: dict):
    pipe = await connect_ipc(endpoint, 8)
    try:
        await pipe.send_envelope(Envelope(seq=1, action=action, raw_json=json.dumps(data)), 1)
        _, _, response = await asyncio.wait_for(pipe.recv_envelope(), 10)
        return json.loads(response.raw_json) if response.kind != "error" else response.error
    finally:
        pipe.close()


async def chat(endpoint: str, data: dict, *, cancel: FixtureServer | None = None):
    pipe = await connect_ipc(endpoint, 8)
    chunks = []
    try:
        await pipe.send_envelope(Envelope(seq=1, action="agent_chat", raw_json=json.dumps(data)), 1)
        while True:
            _, flags, response = await asyncio.wait_for(pipe.recv_envelope(), 20)
            assert response.kind != "error", response.error
            chunk = json.loads(response.raw_json)
            chunks.append(chunk)
            if cancel and chunk["kind"] == "task_started":
                assert await asyncio.to_thread(cancel.entered_cancel.wait, 5)
                start = time.monotonic()
                ack = await request(endpoint, "agent_cancel", {"task_id": chunk["task_id"]})
                assert ack["cancel_requested"]
            if flags & FLAG_STREAM_END:
                assert chunk["is_final"]
                if cancel:
                    assert time.monotonic() - start < 3
                return chunks
    finally:
        pipe.close()


async def check_server_shutdown(endpoint: str):
    async def ignore(transport):
        pass

    server = IpcServer(endpoint, ignore)
    task = asyncio.create_task(server.serve_forever())
    client = await connect_ipc(endpoint, 5)
    client.close()
    task.cancel()
    try:
        await asyncio.wait_for(task, 3)
    except asyncio.CancelledError:
        pass
    finally:
        server.stop()
        await server.drain_clients()


async def smoke():
    server = FixtureServer(("127.0.0.1", 0), FixtureHandler)
    runner = threading.Thread(target=server.serve_forever, daemon=True)
    runner.start()
    try:
        with tempfile.TemporaryDirectory(prefix="aidu-coding-") as temporary:
            isolated = Path(temporary)
            config = isolated / "config.toml"
            project = isolated / "project"
            project.mkdir()
            source = project / "invoice.py"
            original = b"def total(subtotal, tax):\r\n    return subtotal - tax\r\n"
            source.write_bytes(original)
            (project / "test_invoice.py").write_text(
                "from invoice import total\n\ndef test_total():\n    assert total(5, 2) == 7\n",
                encoding="utf-8",
            )
            platform = "windows" if os.name == "nt" else "linux"
            endpoint = (r"\\.\pipe\aidu-project-smoke-" + uuid.uuid4().hex
                        if os.name == "nt" else str(isolated / "socket"))
            config.write_text(
                f'[paths.{platform}]\nipc_orchestrator = {json.dumps(endpoint)}\n'
                f'[[ui.gguf.{platform}.profiles]]\nid = "fixture"\nname = "{server.model_id}"\n'
                f'model = "test.gguf"\nport = {server.server_port}\ncontext = 4096\n',
                encoding="utf-8",
            )
            base = {"project_root": str(project), "thread_id": "shared-fixture"}
            req = {**base, "prompt": "Fix the invoice total", "model_override": "fixture"}
            await check_server_shutdown(endpoint)
            with runtime(config):
                path_escape = await request(endpoint, "thread_restore", {**base, "thread_id": "../escape"})
                assert path_escape["code"] == "REQUEST_FAILED"
                rejected_flag = await request(endpoint, "agent_chat", {**req, "allow_write": "false"})
                assert rejected_flag["code"] == "REQUEST_FAILED"
                for invalid in ({"enabled_tools": None}, {"enabled_tools": ["patch"]},
                                {"enabled_tools": [1]}, {"system_message": []},
                                {"history": [{"role": "system", "content": "not guidance"}]}):
                    failure = await request(endpoint, "agent_chat", {**req, **invalid})
                    assert failure["code"] == "REQUEST_FAILED", failure
                rejected = await chat(endpoint, {**req, "request_id": "readonly"})
                assert rejected[-1]["data"]["status"] == "no_changes"
                assert source.read_bytes() == original
                repeated = await chat(endpoint, {**req, "prompt": "OPTIMIZE_READ_FIXTURE", "request_id": "repeated"})
                assert repeated[-1]["text"] == "The repeated-read guard works."
                cancel = await chat(endpoint, {**req, "prompt": "CANCEL_FIXTURE", "request_id": "cancel",
                                               "allow_write": True, "allow_test": True}, cancel=server)
                assert cancel[-1]["data"]["status"] == "cancelled"
                assert source.read_bytes() == original
                server.release_cancel.set()
                apply = {**req, "request_id": "apply", "allow_write": True, "allow_test": True}
                chunks = await chat(endpoint, apply)
                assert any(chunk["kind"] == "tool_call" and chunk["data"].get("action") == "read_file"
                           for chunk in chunks)
                done = chunks[-1]
                assert done["data"]["status"] == "completed", done
                assert done["data"]["changed_files"] == ["invoice.py"]
                assert "+    return subtotal + tax" in done["data"]["diff"]
                assert done["data"]["checks"][-1]["status"] == "passed", done
                assert source.read_bytes() == original.replace(b"subtotal - tax", b"subtotal + tax")
                replay = await chat(endpoint, apply)
                assert [chunk["task_id"] for chunk in replay] == [done["task_id"]]
                events = await request(endpoint, "task_activity_events", {**base, "task_id": done["task_id"]})
                assert any(event["data"].get("path") == "invoice.py" for event in events["events"])
            with runtime(config):
                threads = await request(endpoint, "thread_list", {"project_root": str(project)})
                assert [row["thread_id"] for row in threads["threads"]] == [base["thread_id"]]
                load = await request(endpoint, "thread_load", {"thread_id": base["thread_id"]})
                assert load["model_profile_id"] == "fixture"
                assert any(task["status"] == "cancelled" for task in load["tasks"])
                assert any("Tests: passed" in turn["text"] for turn in load["turns"])
                continued = await chat(endpoint, {**base, "prompt": "RESUME_FIXTURE", "request_id": "continued"})
                assert continued[-1]["text"] == "Confirmed the saved session and updated invoice."
                moved = isolated / "elsewhere"
                moved.mkdir()
                bad = await request(endpoint, "thread_restore", {**base, "project_root": str(moved)})
                assert bad["code"] == "REQUEST_FAILED"
                (moved / "invoice.py").write_bytes(original)
                (moved / "test_invoice.py").write_text(
                    "from invoice import total\n\ndef test_intentional_failure():\n    assert total(5, 2) == -99\n",
                    encoding="utf-8",
                )
                failed = await chat(endpoint, {**apply, "request_id": "failed-test", "project_root": str(moved),
                                               "thread_id": "failing-fixture",
                                               "enabled_tools": ["read_file", "edit_file", "run_tests"]})
                assert failed[-1]["kind"] == "error"
                outcome = failed[-1]["data"]
                assert outcome["status"] == "verification_failed"
                assert outcome["checks"][-1]["status"] == "failed"
                assert "FAILED" in failed[-1]["text"] and "+    return subtotal + tax" in failed[-1]["text"]
                assert "return subtotal + tax" in (moved / "invoice.py").read_text(encoding="utf-8")

                sandbox = isolated / "restricted"
                sandbox.mkdir()
                (sandbox / "invoice.py").write_bytes(original)
                (sandbox / "AGENTS.md").write_text("AGENTS-PRIVATE", encoding="utf-8")
                restricted = {**req, "project_root": str(sandbox), "thread_id": "restricted-fixture"}
                cases = [([], {"allow_write": True, "allow_test": True})] * 3 + [
                    (["edit_file", "run_tests"], {"allow_write": True, "allow_test": True}),
                    (["create_file"], {"allow_write": False}),
                ]
                for attempt, (tools, flags) in enumerate(cases):
                    locked = await chat(endpoint, {**restricted, "prompt": f"TOOL_LOCKDOWN_FIXTURE {attempt}",
                                                   "system_message": "Honor the fixture guidance.",
                                                   "enabled_tools": tools, **flags})
                    assert locked[-1]["text"] == "No project tools authorized.", locked[-1]
                    assert not any(chunk["kind"] == "tool_call" and chunk["data"].get("action") != "finish"
                                   for chunk in locked)
                    assert (sandbox / "invoice.py").read_bytes() == original

                created = await chat(endpoint, {**restricted, "prompt": "CREATE_ONLY_FIXTURE",
                                                "enabled_tools": ["create_file"], "allow_write": True, "allow_test": True})
                assert created[-1]["data"]["changed_files"] == ["new_label.txt"]
                assert created[-1]["data"]["checks"][-1]["status"] == "skipped"
                assert not any(chunk["data"].get("action") == "verify" for chunk in created)
                assert (sandbox / "new_label.txt").read_text(encoding="utf-8") == "new label"
                assert (sandbox / "invoice.py").read_bytes() == original

                edited = await chat(endpoint, {**restricted, "prompt": "EDIT_ONLY_FIXTURE",
                                               "enabled_tools": ["read_file", "edit_file", "run_tests"],
                                               "allow_write": True, "allow_test": False})
                assert edited[-1]["data"]["changed_files"] == ["invoice.py"]
                assert edited[-1]["data"]["checks"][-1]["status"] == "skipped"
                assert not (sandbox / "unexpected.txt").exists()
                assert (sandbox / "invoice.py").read_bytes() == original.replace(b"subtotal - tax", b"subtotal + tax")

                transfer = {**restricted, "thread_id": "direct-chat-fixture"}
                gui_turns = [{"role": "user", "text": "Remember this invoice."},
                             {"role": "ai", "text": "Saved conversation context.", "model": "fixture-chat"}]
                for _ in range(2):
                    restored = await request(endpoint, "thread_restore", {**transfer, "turns": gui_turns})
                    assert [turn["role"] for turn in restored["turns"]] == ["user", "assistant"]
                last_turn = restored["turns"][-1]
                direct_history = [{"role": "assistant", "content": "Client-formatted text", "task_id": last_turn["task_id"]},
                                  {"role": "user", "content": "Add another detail."},
                                  {"role": "assistant", "content": "New direct chat context."}]
                adopted = await chat(endpoint, {**transfer, "prompt": "HISTORY_FIXTURE", "enabled_tools": [],
                                                "history": direct_history})
                assert adopted[-1]["text"] == "Confirmed the direct chat context."
                stale_history = [*direct_history, {"role": "assistant", "content": "Conflicting older history."}]
                stale = await chat(endpoint, {**transfer, "prompt": "HISTORY_FIXTURE", "enabled_tools": [],
                                              "history": stale_history})
                assert stale[-1]["text"] == adopted[-1]["text"]
                loaded = await request(endpoint, "thread_load", transfer)
                assert [turn["text"] for turn in loaded["turns"]].count("New direct chat context.") == 1
                assert not any(turn["text"] == "Conflicting older history." for turn in loaded["turns"])
                assert len(loaded["tasks"]) == 2
    finally:
        server.release_cancel.set()
        server.shutdown()
        server.server_close()
        runner.join(2)
    print("Passed: pipe, permissions, chat history, repeated reads, cancellation, edits, pytest, diff, idempotency, and restart.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serve-model", action="store_true")
    parser.add_argument("--port", type=int, default=0)
    parser.add_argument("--model-id", default="test-gguf")
    args = parser.parse_args()
    if not args.serve_model:
        asyncio.run(smoke())
        return
    with FixtureServer(("127.0.0.1", args.port), FixtureHandler) as server:
        server.model_id = args.model_id
        print(f"Model fixture listening on 127.0.0.1:{server.server_port} as {server.model_id}", flush=True)
        server.serve_forever()


if __name__ == "__main__":
    main()
