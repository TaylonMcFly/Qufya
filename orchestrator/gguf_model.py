"""Structured coding requests to a manually configured local llama-server."""

from __future__ import annotations

import asyncio
import concurrent.futures
import json
import os
import re
import threading
import time
from pathlib import PureWindowsPath
from typing import Any


def select_profile(config: dict, platform: str, profile_id: str) -> dict:
    if not profile_id:
        raise ValueError("Select a configured GGUF profile before starting this project session.")
    profiles = config.get("ui", {}).get("gguf", {}).get(platform, {}).get("profiles", [])
    for profile in profiles:
        if profile.get("id") != profile_id:
            continue
        if not profile.get("model") or type(profile.get("port")) is not int or not 1 <= profile["port"] <= 65535:
            raise ValueError("The selected GGUF profile needs a model path and a valid port.")
        return profile
    raise ValueError("The selected GGUF profile is no longer configured.")


class GgufModel:
    def __init__(self, profile: dict, cancelled: threading.Event, loop: asyncio.AbstractEventLoop):
        self.profile = profile
        self.cancelled = cancelled
        self.loop = loop
        self.name = profile.get("name") or profile["id"]
        self.context = max(512, int(profile.get("context", 4096)))
        self._wire_model: str | None = None
        self._lock = threading.Lock()
        self._pending: concurrent.futures.Future | None = None

    def cancel(self) -> None:
        self.cancelled.set()
        with self._lock:
            if self._pending is not None:
                self._pending.cancel()

    def _json_request(self, path: str, deadline: float, body: dict | None = None) -> Any:
        with self._lock:
            if self.cancelled.is_set():
                raise InterruptedError("Coding task cancelled.")
            self._pending = asyncio.run_coroutine_threadsafe(self._http_json(path, deadline, body), self.loop)
            pending = self._pending
        try:
            return pending.result()
        except concurrent.futures.CancelledError as error:
            raise InterruptedError("Coding task cancelled.") from error
        except (OSError, EOFError, ValueError) as error:
            raise RuntimeError(f"GGUF server on 127.0.0.1:{self.profile['port']} failed at {path}: "
                               f"{type(error).__name__}.") from error
        finally:
            with self._lock:
                self._pending = None

    async def _http_json(self, path: str, deadline: float, body: dict | None) -> Any:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("Coding task time budget exhausted.")
        payload = json.dumps(body, ensure_ascii=False).encode("utf-8") if body is not None else b""
        method = "GET" if body is None else "POST"
        port = self.profile["port"]
        async with asyncio.timeout(remaining):
            reader, writer = await asyncio.wait_for(asyncio.open_connection("127.0.0.1", port), 2)
            try:
                headers = (f"{method} {path} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nConnection: close\r\n"
                           f"Content-Type: application/json\r\nContent-Length: {len(payload)}\r\n\r\n")
                writer.write(headers.encode("ascii") + payload)
                await writer.drain()
                response = await reader.readuntil(b"\r\n\r\n")
                status_line, *lines = response.decode("iso-8859-1").strip().split("\r\n")
                status = int(status_line.split()[1])
                fields = dict((line.split(":", 1)[0].casefold(), line.split(":", 1)[1].strip()) for line in lines)
                data = json.loads(await read_body(reader, fields))
            finally:
                writer.close()
        if status != 200:
            error = data.get("error", {}) if isinstance(data, dict) else {}
            message = str(error.get("message", "")) if isinstance(error, dict) else ""
            if status == 400 and ("context" in message.lower() or "n_ctx" in message):
                tokens = re.search(r"(?:n_prompt_tokens|prompt has|prompt tokens)\D{0,8}(\d+)", message)
                raise ContextLimit(int(tokens[1]) if tokens else None)
            raise RuntimeError(f"GGUF server returned HTTP {status} for {path}.")
        return data

    def _resolve_model(self, deadline: float) -> str:
        data = self._json_request("/v1/models", deadline)
        configured_path = self.profile["model"]
        configured_name = PureWindowsPath(configured_path).name
        accepted = {self.profile["id"], self.name, configured_name, configured_path}
        accepted = {os.path.normcase(item.replace("\\", "/")) for item in accepted}
        for model in data.get("data", []) if isinstance(data, dict) else []:
            model_id = model.get("id") if isinstance(model, dict) else None
            if isinstance(model_id, str) and os.path.normcase(model_id.replace("\\", "/")) in accepted:
                return model_id
        raise RuntimeError(f"The server on port {self.profile['port']} does not report the selected GGUF model "
                           f"{self.name}. Start that profile and retry.")

    def request(self, *, system_prompt: str, user_prompt: str, schema: dict, temperature: float,
                deadline: float, **_: Any) -> tuple[dict, str]:
        if self._wire_model is None:
            self._wire_model = self._resolve_model(deadline)
        max_tokens = min(1200, max(160, self.context // 4))
        body = {
            "model": self._wire_model,
            "messages": [{"role": "system", "content": system_prompt}, {"role": "user", "content": user_prompt}],
            "temperature": temperature,
            "max_tokens": max_tokens,
            "stream": False,
            "response_format": {"type": "json_object", "schema": schema},
        }
        try:
            data = self._json_request("/v1/chat/completions", deadline, body)
        except ContextLimit as error:
            if error.tokens is None or (remaining := self.context - error.tokens - 16) < 96 or remaining >= max_tokens:
                raise RuntimeError("The GGUF context is too small for this project observation.") from error
            body["max_tokens"] = remaining
            data = self._json_request("/v1/chat/completions", deadline, body)
        try:
            choice = data["choices"][0]
            if choice.get("finish_reason") == "length":
                raise RuntimeError("The GGUF response reached its output limit. Request a smaller edit.")
            action = json.loads(choice["message"]["content"])
            if not isinstance(action, dict):
                raise TypeError
        except (KeyError, IndexError, TypeError, ValueError) as error:
            raise RuntimeError("The GGUF model did not return a structured coding action.") from error
        return action, self.name


async def read_body(reader: asyncio.StreamReader, headers: dict[str, str]) -> bytes:
    limit = 2_000_000
    data = bytearray()
    if headers.get("transfer-encoding", "").casefold() == "chunked":
        while True:
            size = int((await reader.readuntil(b"\r\n")).split(b";", 1)[0], 16)
            if size == 0:
                break
            if size < 0 or len(data) + size > limit:
                raise ValueError("Invalid HTTP chunk size.")
            data += await reader.readexactly(size)
            if await reader.readexactly(2) != b"\r\n":
                raise ValueError("Invalid HTTP chunk terminator.")
    elif "content-length" in headers:
        size = int(headers["content-length"])
        if not 0 <= size <= limit:
            raise ValueError("Invalid HTTP body size.")
        return await reader.readexactly(size)
    else:
        while chunk := await reader.read(65536):
            if len(data) + len(chunk) > limit:
                raise ValueError("Oversized HTTP response.")
            data += chunk
    return bytes(data)


class ContextLimit(Exception):
    def __init__(self, tokens: int | None):
        super().__init__()
        self.tokens = tokens
