"""Localhost Vial-inspired web configurator server (Python stdlib, zero extra deps)."""

from __future__ import annotations

import json
import logging
import queue
import threading
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any, Callable

log = logging.getLogger(__name__)

STATIC_DIR = Path(__file__).resolve().parent / "static"


class WebConfigServer:
    """Serves the interactive Fire TV remote SVG configurator and live SSE events."""

    def __init__(
        self,
        host: str,
        port: int,
        get_state: Callable[[], dict[str, Any]],
        on_save_config: Callable[[dict[str, Any]], dict[str, Any]],
        on_test_action: Callable[[dict[str, Any]], None],
        on_set_learn_mode: Callable[[bool], None],
    ) -> None:
        self.host = host
        self.port = port
        self._get_state = get_state
        self._on_save_config = on_save_config
        self._on_test_action = on_test_action
        self._on_set_learn_mode = on_set_learn_mode
        self._clients_lock = threading.Lock()
        self._clients: list[queue.Queue[str]] = []
        self._server: ThreadingHTTPServer | None = None
        self._thread: threading.Thread | None = None

    @property
    def url(self) -> str:
        return f"http://{self.host}:{self.port}"

    def broadcast(self, event: dict[str, Any]) -> None:
        payload = f"data: {json.dumps(event)}\n\n"
        with self._clients_lock:
            dead: list[queue.Queue[str]] = []
            for q in self._clients:
                try:
                    q.put_nowait(payload)
                except queue.Full:
                    dead.append(q)
            for q in dead:
                self._clients.remove(q)

    def _register_sse(self) -> queue.Queue[str]:
        q: queue.Queue[str] = queue.Queue(maxsize=100)
        with self._clients_lock:
            self._clients.append(q)
        return q

    def _unregister_sse(self, q: queue.Queue[str]) -> None:
        with self._clients_lock:
            if q in self._clients:
                self._clients.remove(q)
            if not self._clients:
                self._on_set_learn_mode(False)

    def start(self) -> None:
        parent = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, fmt: str, *args: Any) -> None:
                log.debug("WebUI: " + fmt, *args)

            def _send_json(self, obj: Any, status: int = HTTPStatus.OK) -> None:
                body = json.dumps(obj).encode("utf-8")
                self.send_response(status)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self) -> None:
                if self.path in ("/", "/index.html"):
                    html_path = STATIC_DIR / "index.html"
                    data = html_path.read_bytes()
                    self.send_response(HTTPStatus.OK)
                    self.send_header("Content-Type", "text/html; charset=utf-8")
                    self.send_header("Content-Length", str(len(data)))
                    self.send_header("Cache-Control", "no-store")
                    self.end_headers()
                    self.wfile.write(data)
                    return

                if self.path == "/api/state":
                    self._send_json(parent._get_state())
                    return

                if self.path == "/api/events":
                    self.send_response(HTTPStatus.OK)
                    self.send_header("Content-Type", "text/event-stream")
                    self.send_header("Cache-Control", "no-cache")
                    self.send_header("Connection", "keep-alive")
                    self.end_headers()
                    q = parent._register_sse()
                    try:
                        # Send initial state snapshot
                        init = f"data: {json.dumps({'type': 'state', **parent._get_state()})}\n\n"
                        self.wfile.write(init.encode("utf-8"))
                        self.wfile.flush()
                        while True:
                            try:
                                msg = q.get(timeout=15.0)
                            except queue.Empty:
                                msg = ": ping\n\n"
                            self.wfile.write(msg.encode("utf-8"))
                            self.wfile.flush()
                    except (BrokenPipeError, ConnectionResetError, OSError):
                        pass
                    finally:
                        parent._unregister_sse(q)
                    return

                self.send_error(HTTPStatus.NOT_FOUND)

            def do_POST(self) -> None:
                length = int(self.headers.get("Content-Length", "0"))
                raw = self.rfile.read(length) if length > 0 else b"{}"
                try:
                    body = json.loads(raw.decode("utf-8"))
                except Exception as exc:
                    self._send_json({"ok": False, "error": str(exc)}, HTTPStatus.BAD_REQUEST)
                    return

                if self.path == "/api/config":
                    try:
                        updated = parent._on_save_config(body)
                        self._send_json({"ok": True, "config": updated})
                    except Exception as exc:
                        log.exception("Failed saving config")
                        self._send_json({"ok": False, "error": str(exc)}, HTTPStatus.BAD_REQUEST)
                    return

                if self.path == "/api/test":
                    try:
                        threading.Thread(
                            target=parent._on_test_action, args=(body,), daemon=True
                        ).start()
                        self._send_json({"ok": True})
                    except Exception as exc:
                        self._send_json({"ok": False, "error": str(exc)}, HTTPStatus.BAD_REQUEST)
                    return

                if self.path == "/api/learn":
                    parent._on_set_learn_mode(bool(body.get("enabled", False)))
                    self._send_json({"ok": True})
                    return

                self.send_error(HTTPStatus.NOT_FOUND)

        self._server = ThreadingHTTPServer((self.host, self.port), Handler)
        self._server.daemon_threads = True
        self._thread = threading.Thread(
            target=self._server.serve_forever, name="fire-talker-webui", daemon=True
        )
        self._thread.start()
        log.info("Configurator Web UI running at %s", self.url)

    def stop(self) -> None:
        if self._server is not None:
            self._server.shutdown()
            self._server.server_close()
            self._server = None
