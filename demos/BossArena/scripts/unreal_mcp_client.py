"""Reusable stdio MCP client for @runreal/unreal-mcp."""

from __future__ import annotations

import base64
import json
import queue
import shutil
import subprocess
import threading
import time
from pathlib import Path
from typing import Any


class UnrealMCPClient:
    """Synchronous JSON-RPC 2.0 client over stdio for @runreal/unreal-mcp."""

    def __init__(self, command: list[str] | None = None, startup_timeout_s: float = 30.0) -> None:
        self._command = command or ["npx.cmd", "-y", "@runreal/unreal-mcp"]
        self._startup_timeout_s = startup_timeout_s
        self._proc: subprocess.Popen[str] | None = None
        self._responses: queue.Queue[dict[str, Any]] = queue.Queue()
        self._stderr_lines: list[str] = []
        self._next_id = 1
        self._threads: list[threading.Thread] = []

    def __enter__(self) -> UnrealMCPClient:
        self.connect()
        return self

    def __exit__(self, *_: object) -> None:
        self.close()

    def connect(self) -> None:
        if self._proc is not None:
            return
        self._proc = subprocess.Popen(
            self._command,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            bufsize=1,
        )
        t_out = threading.Thread(target=self._read_stdout, daemon=True)
        t_err = threading.Thread(target=self._read_stderr, daemon=True)
        t_out.start()
        t_err.start()
        self._threads = [t_out, t_err]

        self._request(
            "initialize",
            {
                "protocolVersion": "2024-11-05",
                "capabilities": {},
                "clientInfo": {"name": "bossarena-scene-builder", "version": "0.1.0"},
            },
            timeout=self._startup_timeout_s,
        )
        self._notify("notifications/initialized")

    def ensure_editor_connected(
        self,
        *,
        engine_path: str = r"E:\Epic Games\UE_5.8",
        project_path: str = r"E:\EmbodiedUE\demos\BossArena",
        wait_s: float = 15.0,
    ) -> dict[str, Any]:
        self.call_tool_text("set_unreal_engine_path", {"path": engine_path})
        self.call_tool_text("set_unreal_project_path", {"path": project_path})
        deadline = time.monotonic() + wait_s
        last_err: Exception | None = None
        while time.monotonic() < deadline:
            try:
                text = self.call_tool_text("editor_get_map_info", timeout=10.0)
                return json.loads(text)
            except Exception as exc:  # noqa: BLE001
                last_err = exc
                time.sleep(0.5)
        raise RuntimeError(f"Unreal Editor MCP node did not become available within {wait_s}s: {last_err}")

    def close(self) -> None:
        if self._proc is None:
            return
        try:
            if self._proc.stdin:
                self._proc.stdin.close()
        except OSError:
            pass
        try:
            self._proc.terminate()
            self._proc.wait(timeout=5.0)
        except (OSError, subprocess.TimeoutExpired):
            try:
                self._proc.kill()
            except OSError:
                pass
        self._proc = None

    def _read_stdout(self) -> None:
        assert self._proc and self._proc.stdout
        for raw in self._proc.stdout:
            line = raw.strip()
            if not line:
                continue
            try:
                msg = json.loads(line)
            except json.JSONDecodeError:
                self._stderr_lines.append(f"[non-json stdout] {line}")
                continue
            if "id" in msg:
                self._responses.put(msg)

    def _read_stderr(self) -> None:
        assert self._proc and self._proc.stderr
        for raw in self._proc.stderr:
            line = raw.rstrip()
            if line:
                self._stderr_lines.append(line)

    def _notify(self, method: str, params: dict[str, Any] | None = None) -> None:
        if self._proc is None or self._proc.stdin is None:
            raise RuntimeError("MCP client is not connected")
        payload: dict[str, Any] = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            payload["params"] = params
        self._proc.stdin.write(json.dumps(payload) + "\n")
        self._proc.stdin.flush()

    def _request(
        self, method: str, params: dict[str, Any] | None = None, *, timeout: float = 60.0
    ) -> dict[str, Any]:
        if self._proc is None or self._proc.stdin is None:
            raise RuntimeError("MCP client is not connected")
        req_id = self._next_id
        self._next_id += 1
        payload: dict[str, Any] = {"jsonrpc": "2.0", "id": req_id, "method": method}
        if params is not None:
            payload["params"] = params
        self._proc.stdin.write(json.dumps(payload) + "\n")
        self._proc.stdin.flush()
        while True:
            try:
                msg = self._responses.get(timeout=timeout)
            except queue.Empty as exc:
                tail = "\n".join(self._stderr_lines[-10:])
                raise TimeoutError(
                    f"Timed out waiting {timeout}s for MCP response to {method}.\n{tail}"
                ) from exc
            if msg.get("id") != req_id:
                continue
            if "error" in msg:
                raise RuntimeError(f"MCP error for {method}: {msg['error']}")
            return msg.get("result", {})

    def call_tool(
        self, name: str, arguments: dict[str, Any] | None = None, *, timeout: float = 120.0
    ) -> dict[str, Any]:
        result = self._request(
            "tools/call",
            {"name": name, "arguments": arguments or {}},
            timeout=timeout,
        )
        if result.get("isError"):
            texts = [c.get("text", "") for c in result.get("content", []) if c.get("type") == "text"]
            raise RuntimeError(f"MCP tool '{name}' failed: {' | '.join(texts) or result}")
        return result

    def call_tool_text(
        self, name: str, arguments: dict[str, Any] | None = None, *, timeout: float = 120.0
    ) -> str:
        result = self.call_tool(name, arguments, timeout=timeout)
        texts = [c.get("text", "") for c in result.get("content", []) if c.get("type") == "text"]
        return "\n".join(texts)

    def run_python(self, code: str, *, timeout: float = 180.0) -> str:
        text = self.call_tool_text("editor_run_python", {"code": code}, timeout=timeout)
        # Strip MCP header/footer if present or return cleanly
        return text

    def take_screenshot(self, output_path: Path, *, timeout: float = 60.0) -> Path:
        result = self.call_tool("editor_take_screenshot", {}, timeout=timeout)
        output_path.parent.mkdir(parents=True, exist_ok=True)
        for item in result.get("content", []):
            if item.get("type") == "image" and item.get("data"):
                output_path.write_bytes(base64.b64decode(item["data"]))
                return output_path
            if item.get("type") == "text":
                text = item.get("text", "").strip()
                if "data:image/" in text and "base64," in text:
                    b64 = text.split("base64,", 1)[1].strip()
                    output_path.write_bytes(base64.b64decode(b64))
                    return output_path
                candidate = Path(text)
                if candidate.suffix.lower() in {".png", ".jpg", ".jpeg"}:
                    deadline = time.monotonic() + 8.0
                    while time.monotonic() < deadline:
                        if candidate.is_file() and candidate.stat().st_size > 0:
                            shutil.copy2(candidate, output_path)
                            return output_path
                        time.sleep(0.2)
        raise RuntimeError(f"editor_take_screenshot returned no PNG image payload: {result}")
