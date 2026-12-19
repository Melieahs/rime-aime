#!/usr/bin/env python3
"""Tiny configurable mock LLM HTTP server used by the integration tests."""
from __future__ import annotations

import json
import re
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


class ServerState:
    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.requests: list[dict] = []
        self.status = 200
        self.delay = 0.0
        self.reply = "默认回复"
        self.reply_template: str | None = None
        self.mapping: dict[str, str] = {}
        self.mode: str | None = None  # "openai" | "anthropic"; None = by path


class _Handler(BaseHTTPRequestHandler):
    server_version = "MockLLM/1.0"

    def log_message(self, fmt, *args):  # noqa: A003 - silence default logging
        return

    def _suggestion_for(self, body: dict) -> str:
        state: ServerState = self.server.state  # type: ignore[attr-defined]
        messages = body.get("messages") or []
        user_text = ""
        for message in messages:
            if isinstance(message, dict) and message.get("role") == "user":
                content = message.get("content", "")
                if isinstance(content, str):
                    user_text = content
                elif isinstance(content, list):
                    user_text = "".join(
                        part.get("text", "")
                        for part in content
                        if isinstance(part, dict)
                    )
        match = re.search(r"拼音：([A-Za-z']+)", user_text)
        pinyin = match.group(1) if match else ""
        with state.lock:
            if pinyin in state.mapping:
                return state.mapping[pinyin]
            if state.reply_template:
                return state.reply_template.replace("{pinyin}", pinyin)
            return state.reply

    def do_POST(self):  # noqa: N802 - BaseHTTPRequestHandler API
        state: ServerState = self.server.state  # type: ignore[attr-defined]
        length = int(self.headers.get("Content-Length", "0") or 0)
        raw = self.rfile.read(length)
        try:
            body = json.loads(raw.decode("utf-8"))
        except Exception:
            body = {}

        with state.lock:
            state.requests.append(
                {
                    "path": self.path,
                    "headers": {k.lower(): v for k, v in self.headers.items()},
                    "body": body,
                    "raw": raw.decode("utf-8", "replace"),
                    "time": time.time(),
                }
            )
            delay = state.delay
            status = state.status

        if delay > 0:
            time.sleep(delay)

        mode = state.mode or (
            "anthropic" if "messages" in self.path and "chat" not in self.path else "openai"
        )
        if status != 200:
            payload = json.dumps(
                {"error": {"message": "mock failure", "type": "mock_error"}}
            ).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
            return

        suggestion = self._suggestion_for(body)
        if mode == "anthropic":
            payload = json.dumps(
                {
                    "id": "msg_mock",
                    "type": "message",
                    "role": "assistant",
                    "model": body.get("model", "mock-model"),
                    "content": [{"type": "text", "text": suggestion}],
                    "stop_reason": "end_turn",
                    "usage": {"input_tokens": 1, "output_tokens": 1},
                },
                ensure_ascii=False,
            ).encode("utf-8")
        else:
            payload = json.dumps(
                {
                    "id": "chatcmpl-mock",
                    "object": "chat.completion",
                    "model": body.get("model", "mock-model"),
                    "choices": [
                        {
                            "index": 0,
                            "message": {"role": "assistant", "content": suggestion},
                            "finish_reason": "stop",
                        }
                    ],
                    "usage": {"prompt_tokens": 1, "completion_tokens": 1},
                },
                ensure_ascii=False,
            ).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


class MockLLMServer:
    def __init__(self, host: str = "127.0.0.1", port: int = 0) -> None:
        self.state = ServerState()
        self.httpd = ThreadingHTTPServer((host, port), _Handler)
        self.httpd.state = self.state  # type: ignore[attr-defined]
        self.httpd.daemon_threads = True
        self._thread: threading.Thread | None = None

    @property
    def host(self) -> str:
        return self.httpd.server_address[0]

    @property
    def port(self) -> int:
        return int(self.httpd.server_address[1])

    @property
    def requests(self) -> list[dict]:
        with self.state.lock:
            return list(self.state.requests)

    def reset(self) -> None:
        with self.state.lock:
            self.state.requests.clear()

    def start(self) -> "MockLLMServer":
        self._thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self._thread.start()
        return self

    def stop(self) -> None:
        self.httpd.shutdown()
        self.httpd.server_close()
        if self._thread is not None:
            self._thread.join(timeout=2)

    def __enter__(self) -> "MockLLMServer":
        return self.start()

    def __exit__(self, exc_type, exc, tb) -> None:
        self.stop()
