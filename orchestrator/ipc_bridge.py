"""Wire-compatible Protobuf v3 + 12-byte framed IPC bridge over Named Pipes (Win11) and AF_UNIX (Linux)."""

from __future__ import annotations

import asyncio
import ctypes
import logging
import os
import socket
import struct
import sys
import time
from dataclasses import dataclass, field
from typing import Any, Callable, Coroutine

FRAME_MAGIC = 0x41494455
MAX_FRAME_PAYLOAD = 4 * 1024 * 1024
DEFAULT_WINDOW_BYTES = 262144
STREAM_CREDIT_TIMEOUT_SECONDS = 30.0
HEADER_STRUCT = struct.Struct("<IIHH")

FLAG_REQ = 0x0001
FLAG_RESP = 0x0002
FLAG_STREAM_DATA = 0x0004
FLAG_STREAM_END = 0x0008
FLAG_WINDOW_UPDATE = 0x0010
FLAG_CANCEL = 0x0020
FLAG_HEARTBEAT = 0x0040
FLAG_ERROR = 0x0080


# ---- Minimal Zero-Dependency Protobuf v3 Binary Wire Codec (1:1 with schemas/proto/*.proto) ----

def encode_varint(value: int) -> bytes:
    if value < 0:
        value &= 0xFFFFFFFFFFFFFFFF
    out = bytearray()
    while value >= 0x80:
        out.append((value & 0x7F) | 0x80)
        value >>= 7
    out.append(value)
    return bytes(out)


def decode_varint(buf: bytes, pos: int) -> tuple[int, int]:
    val = 0
    shift = 0
    while pos < len(buf) and shift < 64:
        b = buf[pos]
        pos += 1
        val |= (b & 0x7F) << shift
        if not (b & 0x80):
            return val, pos
        shift += 7
    raise ValueError("truncated varint")


def write_tag(buf: bytearray, field_num: int, wire_type: int) -> None:
    buf.extend(encode_varint((field_num << 3) | wire_type))


def write_uint64(buf: bytearray, field_num: int, val: int) -> None:
    if val:
        write_tag(buf, field_num, 0)
        buf.extend(encode_varint(val))


def write_uint32(buf: bytearray, field_num: int, val: int) -> None:
    write_uint64(buf, field_num, val)


def write_bool(buf: bytearray, field_num: int, val: bool) -> None:
    if val:
        write_tag(buf, field_num, 0)
        buf.append(1)


def write_string(buf: bytearray, field_num: int, val: str) -> None:
    if val:
        raw = val.encode("utf-8")
        write_tag(buf, field_num, 2)
        buf.extend(encode_varint(len(raw)))
        buf.extend(raw)


def write_bytes(buf: bytearray, field_num: int, val: bytes) -> None:
    if val:
        write_tag(buf, field_num, 2)
        buf.extend(encode_varint(len(val)))
        buf.extend(val)


def write_submessage(buf: bytearray, field_num: int, sub: bytes) -> None:
    write_tag(buf, field_num, 2)
    buf.extend(encode_varint(len(sub)))
    buf.extend(sub)


def iter_fields(data: bytes):
    pos = 0
    while pos < len(data):
        tag, pos = decode_varint(data, pos)
        field_num = tag >> 3
        wire_type = tag & 0x7
        if wire_type == 0:
            val, pos = decode_varint(data, pos)
            yield field_num, wire_type, val
        elif wire_type == 1:
            val = int.from_bytes(data[pos : pos + 8], "little")
            pos += 8
            yield field_num, wire_type, val
        elif wire_type == 2:
            length, pos = decode_varint(data, pos)
            val = data[pos : pos + length]
            pos += length
            yield field_num, wire_type, val
        elif wire_type == 5:
            val = int.from_bytes(data[pos : pos + 4], "little")
            pos += 4
            yield field_num, wire_type, val
        else:
            raise ValueError(f"unsupported wire type {wire_type}")


@dataclass
class Envelope:
    seq: int = 0
    idempotency_key: str = ""
    session_epoch: int = 0
    kind: str = "none"  # hello | hello_ack | ping | pong | window_update | error | config_sync | payload | method
    hello: dict[str, Any] = field(default_factory=dict)
    hello_ack: dict[str, Any] = field(default_factory=dict)
    ping_ms: int = 0
    pong_ms: int = 0
    pong_epoch: int = 0
    window_update: tuple[int, int] = (0, 0)
    error: dict[str, Any] = field(default_factory=dict)
    config_sync: dict[str, Any] = field(default_factory=dict)
    payload: bytes = b""
    method: str = ""
    action: str = ""
    raw_json: str = ""

    def encode(self) -> bytes:
        buf = bytearray()
        write_uint64(buf, 1, self.seq)
        write_string(buf, 2, self.idempotency_key)
        write_uint64(buf, 3, self.session_epoch)
        if self.kind == "hello":
            sub = bytearray()
            write_string(sub, 1, self.hello.get("client_name", ""))
            write_uint64(sub, 2, int(self.hello.get("last_epoch", 0)))
            write_uint64(sub, 3, int(self.hello.get("last_config_rev", 0)))
            write_uint32(sub, 4, int(self.hello.get("initial_window_bytes", DEFAULT_WINDOW_BYTES)))
            write_submessage(buf, 10, bytes(sub))
        elif self.kind == "hello_ack":
            sub = bytearray()
            write_uint64(sub, 1, int(self.hello_ack.get("session_epoch", 0)))
            write_uint64(sub, 2, int(self.hello_ack.get("config_rev", 0)))
            write_string(sub, 3, self.hello_ack.get("config_sha256", ""))
            write_string(sub, 4, self.hello_ack.get("os_platform", ""))
            write_submessage(buf, 11, bytes(sub))
        elif self.kind == "ping":
            sub = bytearray()
            write_uint64(sub, 1, self.ping_ms)
            write_submessage(buf, 12, bytes(sub))
        elif self.kind == "pong":
            sub = bytearray()
            write_uint64(sub, 1, self.pong_ms)
            write_uint64(sub, 2, self.pong_epoch)
            write_submessage(buf, 13, bytes(sub))
        elif self.kind == "window_update":
            sub = bytearray()
            write_uint32(sub, 1, self.window_update[0])
            write_uint32(sub, 2, self.window_update[1])
            write_submessage(buf, 14, bytes(sub))
        elif self.kind == "error":
            sub = bytearray()
            write_string(sub, 1, self.error.get("code", ""))
            write_string(sub, 2, self.error.get("message", ""))
            write_bool(sub, 3, bool(self.error.get("retryable", False)))
            write_submessage(buf, 15, bytes(sub))
        elif self.kind == "config_sync":
            sub = bytearray()
            write_uint64(sub, 1, int(self.config_sync.get("config_rev", 0)))
            write_string(sub, 2, self.config_sync.get("sha256", ""))
            for s in self.config_sync.get("changed_sections", []):
                write_string(sub, 3, s)
            write_string(sub, 4, self.config_sync.get("source", ""))
            write_submessage(buf, 16, bytes(sub))
        elif self.kind == "payload":
            write_bytes(buf, 20, self.payload)
        elif self.kind == "method":
            write_string(buf, 21, self.method)

        write_string(buf, 30, self.action)
        if self.raw_json:
            write_bytes(buf, 31, self.raw_json.encode("utf-8"))
        return bytes(buf)

    @classmethod
    def decode(cls, data: bytes) -> "Envelope":
        env = cls()
        for f, wt, val in iter_fields(data):
            if f == 1:
                env.seq = int(val)
            elif f == 2:
                env.idempotency_key = val.decode("utf-8")
            elif f == 3:
                env.session_epoch = int(val)
            elif f == 10:
                env.kind = "hello"
                for sf, _, sval in iter_fields(val):
                    if sf == 1:
                        env.hello["client_name"] = sval.decode("utf-8")
                    elif sf == 2:
                        env.hello["last_epoch"] = int(sval)
                    elif sf == 3:
                        env.hello["last_config_rev"] = int(sval)
                    elif sf == 4:
                        env.hello["initial_window_bytes"] = int(sval)
            elif f == 11:
                env.kind = "hello_ack"
                for sf, _, sval in iter_fields(val):
                    if sf == 1:
                        env.hello_ack["session_epoch"] = int(sval)
                    elif sf == 2:
                        env.hello_ack["config_rev"] = int(sval)
                    elif sf == 3:
                        env.hello_ack["config_sha256"] = sval.decode("utf-8")
                    elif sf == 4:
                        env.hello_ack["os_platform"] = sval.decode("utf-8")
            elif f == 12:
                env.kind = "ping"
                for sf, _, sval in iter_fields(val):
                    if sf == 1:
                        env.ping_ms = int(sval)
            elif f == 13:
                env.kind = "pong"
                for sf, _, sval in iter_fields(val):
                    if sf == 1:
                        env.pong_ms = int(sval)
                    elif sf == 2:
                        env.pong_epoch = int(sval)
            elif f == 14:
                env.kind = "window_update"
                sid, delta = 0, 0
                for sf, _, sval in iter_fields(val):
                    if sf == 1:
                        sid = int(sval)
                    elif sf == 2:
                        delta = int(sval)
                env.window_update = (sid, delta)
            elif f == 15:
                env.kind = "error"
                for sf, _, sval in iter_fields(val):
                    if sf == 1:
                        env.error["code"] = sval.decode("utf-8")
                    elif sf == 2:
                        env.error["message"] = sval.decode("utf-8")
                    elif sf == 3:
                        env.error["retryable"] = bool(sval)
            elif f == 16:
                env.kind = "config_sync"
                env.config_sync.setdefault("changed_sections", [])
                for sf, _, sval in iter_fields(val):
                    if sf == 1:
                        env.config_sync["config_rev"] = int(sval)
                    elif sf == 2:
                        env.config_sync["sha256"] = sval.decode("utf-8")
                    elif sf == 3:
                        env.config_sync["changed_sections"].append(sval.decode("utf-8"))
                    elif sf == 4:
                        env.config_sync["source"] = sval.decode("utf-8")
            elif f == 20:
                env.kind = "payload"
                env.payload = bytes(val)
            elif f == 21:
                env.kind = "method"
                env.method = val.decode("utf-8")
            elif f == 30:
                env.action = val.decode("utf-8")
            elif f == 31:
                env.raw_json = val.decode("utf-8")
        return env


# ---- Platform Transport (Windows Named Pipes via kernel32 / Linux AF_UNIX) ----

if sys.platform == "win32":
    from ctypes import wintypes

    _kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    _advapi32 = ctypes.WinDLL("advapi32", use_last_error=True)
    _kernel32.GetCurrentProcess.restype = wintypes.HANDLE
    _kernel32.LocalFree.argtypes = [ctypes.c_void_p]
    _kernel32.LocalFree.restype = ctypes.c_void_p
    _advapi32.OpenProcessToken.argtypes = [wintypes.HANDLE, wintypes.DWORD, ctypes.POINTER(wintypes.HANDLE)]
    _advapi32.OpenProcessToken.restype = wintypes.BOOL
    _advapi32.GetTokenInformation.argtypes = [
        wintypes.HANDLE, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
    ]
    _advapi32.GetTokenInformation.restype = wintypes.BOOL
    _advapi32.ConvertSidToStringSidW.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_wchar_p)]
    _advapi32.ConvertSidToStringSidW.restype = wintypes.BOOL
    _advapi32.ConvertStringSecurityDescriptorToSecurityDescriptorW.argtypes = [
        wintypes.LPCWSTR, wintypes.DWORD, ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(wintypes.DWORD),
    ]
    _advapi32.ConvertStringSecurityDescriptorToSecurityDescriptorW.restype = wintypes.BOOL

    class _SecurityAttributes(ctypes.Structure):
        _fields_ = [
            ("length", wintypes.DWORD),
            ("descriptor", ctypes.c_void_p),
            ("inherit", wintypes.BOOL),
        ]

    def _pipe_security_descriptor() -> ctypes.c_void_p:
        """Grant pipe access to the Windows account that owns this runtime."""
        token = wintypes.HANDLE()
        if not _advapi32.OpenProcessToken(_kernel32.GetCurrentProcess(), 0x0008, ctypes.byref(token)):
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            size = wintypes.DWORD()
            _advapi32.GetTokenInformation(token, 1, None, 0, ctypes.byref(size))
            if not size.value:
                raise ctypes.WinError(ctypes.get_last_error())
            user = ctypes.create_string_buffer(size.value)
            if not _advapi32.GetTokenInformation(token, 1, user, size, ctypes.byref(size)):
                raise ctypes.WinError(ctypes.get_last_error())
            user_sid = ctypes.cast(user, ctypes.POINTER(ctypes.c_void_p))[0]
            sid_text = ctypes.c_wchar_p()
            if not _advapi32.ConvertSidToStringSidW(user_sid, ctypes.byref(sid_text)):
                raise ctypes.WinError(ctypes.get_last_error())
            try:
                descriptor = ctypes.c_void_p()
                sddl = f"D:P(A;;GA;;;{sid_text.value})"
                if not _advapi32.ConvertStringSecurityDescriptorToSecurityDescriptorW(
                    sddl, 1, ctypes.byref(descriptor), None,
                ):
                    raise ctypes.WinError(ctypes.get_last_error())
                return descriptor
            finally:
                _kernel32.LocalFree(ctypes.cast(sid_text, ctypes.c_void_p))
        finally:
            _kernel32.CloseHandle(token)

    INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
    PIPE_ACCESS_DUPLEX = 0x00000003
    PIPE_TYPE_BYTE = 0x00000000
    PIPE_READMODE_BYTE = 0x00000000
    PIPE_WAIT = 0x00000000
    PIPE_REJECT_REMOTE_CLIENTS = 0x00000008
    PIPE_UNLIMITED_INSTANCES = 255
    GENERIC_READ = 0x80000000
    GENERIC_WRITE = 0x40000000
    OPEN_EXISTING = 3
    ERROR_PIPE_CONNECTED = 535

    _kernel32.CreateNamedPipeW.argtypes = [
        wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.DWORD,
        wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
    ]
    _kernel32.CreateNamedPipeW.restype = wintypes.HANDLE
    _kernel32.ConnectNamedPipe.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
    _kernel32.ConnectNamedPipe.restype = wintypes.BOOL
    _kernel32.CreateFileW.argtypes = [
        wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
        wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
    ]
    _kernel32.CreateFileW.restype = wintypes.HANDLE
    _kernel32.ReadFile.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p]
    _kernel32.ReadFile.restype = wintypes.BOOL
    _kernel32.WriteFile.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p]
    _kernel32.WriteFile.restype = wintypes.BOOL
    _kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    _kernel32.CloseHandle.restype = wintypes.BOOL
    _kernel32.DisconnectNamedPipe.argtypes = [wintypes.HANDLE]
    _kernel32.DisconnectNamedPipe.restype = wintypes.BOOL


class FramedTransport:
    """Async-safe framed stream wrapping Win32 NamedPipe handle or POSIX socket."""

    def __init__(self, *, win_handle: int | None = None, sock: socket.socket | None = None, is_server: bool = False):
        self._win_handle = win_handle
        self._sock = sock
        self._is_server = is_server
        self._closed = False
        self._send_credits: dict[int, int] = {}

    def _read_exact_sync(self, n: int) -> bytes:
        buf = bytearray()
        while len(buf) < n:
            if self._closed:
                raise EOFError("transport closed")
            if sys.platform == "win32":
                chunk_size = min(n - len(buf), 65536)
                tmp = (ctypes.c_char * chunk_size)()
                nread = wintypes.DWORD(0)
                ok = _kernel32.ReadFile(self._win_handle, tmp, chunk_size, ctypes.byref(nread), None)
                if not ok or nread.value == 0:
                    raise EOFError("pipe closed")
                buf.extend(tmp[: nread.value])
            else:
                assert self._sock is not None
                chunk = self._sock.recv(n - len(buf))
                if not chunk:
                    raise EOFError("socket closed")
                buf.extend(chunk)
        return bytes(buf)

    def _write_all_sync(self, data: bytes) -> None:
        off = 0
        while off < len(data):
            if self._closed:
                raise EOFError("transport closed")
            if sys.platform == "win32":
                chunk = data[off : off + 65536]
                written = wintypes.DWORD(0)
                ok = _kernel32.WriteFile(self._win_handle, chunk, len(chunk), ctypes.byref(written), None)
                if not ok or written.value == 0:
                    raise EOFError("pipe write failed")
                off += written.value
            else:
                assert self._sock is not None
                sent = self._sock.send(data[off:])
                if sent <= 0:
                    raise EOFError("socket write failed")
                off += sent

    async def send_frame(self, stream_id: int, flags: int, payload: bytes) -> None:
        if len(payload) > MAX_FRAME_PAYLOAD:
            raise ValueError("frame exceeds MAX_FRAME_PAYLOAD")
        if stream_id > 0 and (flags & FLAG_STREAM_DATA):
            if len(payload) > DEFAULT_WINDOW_BYTES:
                raise ValueError("stream frame exceeds the receive window")
            avail = self._send_credits.get(stream_id, DEFAULT_WINDOW_BYTES)
            while avail < len(payload):
                # During a response this coroutine is the connection's sole
                # reader. Consume credit updates only when backpressure needs
                # them; do not create another reader or an unbounded queue.
                try:
                    _sid, update_flags, _payload = await asyncio.wait_for(
                        self.recv_frame(), timeout=STREAM_CREDIT_TIMEOUT_SECONDS)
                except asyncio.TimeoutError as exc:
                    self.close()
                    raise TimeoutError("Timed out waiting for stream receive credit") from exc
                if not (update_flags & FLAG_WINDOW_UPDATE):
                    self.close()
                    raise ValueError("Expected a window update while streaming")
                avail = self._send_credits.get(stream_id, DEFAULT_WINDOW_BYTES)
            self._send_credits[stream_id] = avail - len(payload)
        hdr = HEADER_STRUCT.pack(FRAME_MAGIC, len(payload), stream_id, flags)
        await asyncio.to_thread(self._write_all_sync, hdr + payload)

    async def recv_frame(self) -> tuple[int, int, bytes]:
        hdr = await asyncio.to_thread(self._read_exact_sync, HEADER_STRUCT.size)
        magic, length, stream_id, flags = HEADER_STRUCT.unpack(hdr)
        if magic != FRAME_MAGIC or length > MAX_FRAME_PAYLOAD:
            raise ValueError("invalid frame header")
        payload = await asyncio.to_thread(self._read_exact_sync, length) if length else b""
        if flags & FLAG_WINDOW_UPDATE:
            env = Envelope.decode(payload)
            if env.kind == "window_update":
                sid, delta = env.window_update
                self._send_credits[sid] = min(DEFAULT_WINDOW_BYTES,
                    self._send_credits.get(sid, DEFAULT_WINDOW_BYTES) + delta)
        return stream_id, flags, payload

    async def send_envelope(self, env: Envelope, stream_id: int = 0, flags: int = FLAG_REQ) -> None:
        await self.send_frame(stream_id, flags, env.encode())

    async def recv_envelope(self) -> tuple[int, int, Envelope]:
        sid, flags, payload = await self.recv_frame()
        return sid, flags, Envelope.decode(payload)

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        if sys.platform == "win32" and self._win_handle is not None:
            if self._is_server:
                _kernel32.DisconnectNamedPipe(self._win_handle)
            _kernel32.CloseHandle(self._win_handle)
            self._win_handle = None
        elif self._sock is not None:
            try:
                self._sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                self._sock.close()
            except OSError as exc:
                logging.getLogger(__name__).debug("Socket close ignored: %s", exc)
            self._sock = None


async def connect_ipc(endpoint: str, timeout_sec: float = 3.0) -> FramedTransport:
    deadline = time.monotonic() + timeout_sec
    while True:
        if sys.platform == "win32":
            h = await asyncio.to_thread(
                _kernel32.CreateFileW,
                endpoint,
                GENERIC_READ | GENERIC_WRITE,
                0,
                None,
                OPEN_EXISTING,
                0,
                None,
            )
            if h != INVALID_HANDLE_VALUE and h is not None:
                return FramedTransport(win_handle=h, is_server=False)
        else:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            try:
                await asyncio.to_thread(s.connect, endpoint)
                return FramedTransport(sock=s, is_server=False)
            except OSError:
                s.close()
        if time.monotonic() >= deadline:
            raise TimeoutError(f"Timed out connecting to IPC endpoint {endpoint}")
        await asyncio.sleep(0.03)


class IpcServer:
    def __init__(self, endpoint: str, handler: Callable[[FramedTransport], Coroutine[Any, Any, None]]):
        self.endpoint = endpoint
        self.handler = handler
        self._running = False
        self._unix_sock: socket.socket | None = None
        self._client_tasks: set[asyncio.Task] = set()
        self._client_transports: set[FramedTransport] = set()

    def _start_client(self, tr: FramedTransport) -> None:
        self._client_transports.add(tr)
        task = asyncio.create_task(self._run_client(tr))
        self._client_tasks.add(task)
        task.add_done_callback(self._client_tasks.discard)

    async def _accept_win_loop(self) -> None:
        descriptor = _pipe_security_descriptor()
        attrs = _SecurityAttributes(ctypes.sizeof(_SecurityAttributes), descriptor, False)
        open_mode = PIPE_ACCESS_DUPLEX | 0x00080000  # FILE_FLAG_FIRST_PIPE_INSTANCE
        try:
            while self._running:
                pipe = _kernel32.CreateNamedPipeW(
                    self.endpoint,
                    open_mode,
                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                    PIPE_UNLIMITED_INSTANCES,
                    262144,
                    262144,
                    0,
                    ctypes.byref(attrs),
                )
                if pipe == INVALID_HANDLE_VALUE:
                    raise ctypes.WinError(ctypes.get_last_error())
                open_mode = PIPE_ACCESS_DUPLEX

                def connect() -> bool:
                    connected = _kernel32.ConnectNamedPipe(pipe, None)
                    return bool(connected) or ctypes.get_last_error() == ERROR_PIPE_CONNECTED

                acceptance = asyncio.create_task(asyncio.to_thread(connect))
                try:
                    connected = await asyncio.shield(acceptance)
                except asyncio.CancelledError:
                    self.stop()
                    await acceptance
                    _kernel32.CloseHandle(pipe)
                    raise
                except BaseException:
                    _kernel32.CloseHandle(pipe)
                    raise
                if not connected or not self._running:
                    _kernel32.CloseHandle(pipe)
                    continue
                self._start_client(FramedTransport(win_handle=pipe, is_server=True))
        finally:
            _kernel32.LocalFree(descriptor)

    async def serve_forever(self) -> None:
        self._running = True
        if sys.platform != "win32":
            try:
                os.unlink(self.endpoint)
            except FileNotFoundError:
                logging.getLogger(__name__).debug("No stale UDS endpoint at %s", self.endpoint)
            os.makedirs(os.path.dirname(self.endpoint), exist_ok=True)
            self._unix_sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self._unix_sock.bind(self.endpoint)
            os.chmod(self.endpoint, 0o600)
            self._unix_sock.listen(64)
            while self._running:
                assert self._unix_sock is not None
                client, _ = await asyncio.to_thread(self._unix_sock.accept)
                if not self._running:
                    client.close()
                    break
                tr = FramedTransport(sock=client, is_server=True)
                self._start_client(tr)
        else:
            await self._accept_win_loop()

    async def _run_client(self, tr: FramedTransport) -> None:
        try:
            await self.handler(tr)
        finally:
            tr.close()
            self._client_transports.discard(tr)

    async def drain_clients(self) -> None:
        """Stop active handlers and wait for their cancellation cleanup."""
        tasks = list(self._client_tasks)
        for task in tasks:
            task.cancel()
        for tr in list(self._client_transports):
            tr.close()
        if tasks:
            await asyncio.gather(*tasks, return_exceptions=True)

    def stop(self) -> None:
        self._running = False
        if sys.platform == "win32":
            h = _kernel32.CreateFileW(self.endpoint, GENERIC_READ | GENERIC_WRITE, 0, None, OPEN_EXISTING, 0, None)
            if h != INVALID_HANDLE_VALUE and h is not None:
                _kernel32.CloseHandle(h)
        elif self._unix_sock is not None:
            # Closing a listening Unix socket from another thread does not
            # reliably interrupt the blocking accept() used by to_thread().
            # Wake it with a local connection so service shutdown can finish.
            try:
                wake = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                wake.settimeout(0.2)
                wake.connect(self.endpoint)
                wake.close()
            except OSError:
                pass
            try:
                self._unix_sock.close()
            except OSError as exc:
                logging.getLogger(__name__).debug("Server UDS close ignored: %s", exc)
