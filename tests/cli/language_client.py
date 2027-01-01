"""An editor for tests: it speaks the Language Server Protocol with `xray lsp`.

Every wait has a limit and ends with an event, never after a fixed time.
"""

from __future__ import annotations

import json
import queue
import subprocess
import threading
import time
from pathlib import Path
from typing import Callable
from urllib.parse import urlparse
from urllib.request import url2pathname

LIMIT = 240  # Seconds for one answer, long enough for a sanitizer build on a busy machine
CANCELLED = -32800


def frame(message: dict) -> bytes:
    body = json.dumps({"jsonrpc": "2.0", **message}, ensure_ascii=False).encode("utf-8")
    return b"Content-Length: %d\r\n\r\n" % len(body) + body


def units(text: str) -> int:
    """The length of a text as the protocol counts it."""
    return len(text.encode("utf-16-le")) // 2


def position(text: str, offset: int) -> dict:
    start = text.rfind("\n", 0, offset) + 1
    return {"line": text.count("\n", 0, offset), "character": units(text[start:offset])}


def path_of(uri: str) -> Path:
    return Path(url2pathname(urlparse(uri).path)).resolve()


class Editor:
    """One server with everything that it said."""

    def __init__(self, xray: Path, folders: list[Path], work: Path, environment: dict[str, str],
                 capabilities: dict | None = None) -> None:
        self.errors = open(work / "stderr.txt", "w+", encoding="utf-8")
        self.process = subprocess.Popen([str(xray), "lsp"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=self.errors, cwd=work, env=environment)
        self.inbox: queue.Queue[dict | None] = queue.Queue()
        self.diagnostics: dict[Path, list[dict]] = {}
        self.published: list[dict] = []    # The parameters of every publication, in order
        self.indexed = 0                   # How often the index of the workspace was completed
        self.refreshed: list[str] = []     # What the server asked to show anew: inlayHint, codeLens, semanticTokens
        self.answers: dict[int, dict] = {}
        self.texts: dict[Path, str] = {}
        self.versions: dict[Path, int] = {}
        self.last_id = 0
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()
        self.folders = [{"uri": folder.as_uri(), "name": folder.name} for folder in folders]
        self.capabilities = {"window": {"workDoneProgress": True}, "textDocument": {
            "rename": {"prepareSupport": True},
            "codeAction": {"codeActionLiteralSupport": {"codeActionKind": {"valueSet": ["quickfix"]}}}}}
        if capabilities is not None:
            self.capabilities = capabilities

    def start(self) -> dict:
        result = self.ask("initialize", processId=None, rootUri=None, capabilities=self.capabilities,
                          workspaceFolders=self.folders)
        self.tell("initialized")
        return result

    # Messages

    def _read(self) -> None:
        stream = self.process.stdout
        while True:
            length = 0
            while (line := stream.readline()) not in (b"\r\n", b""):
                name, value = line.split(b":", 1)
                if name.lower() == b"content-length":
                    length = int(value)
            body = stream.read(length)
            if not length or len(body) < length:
                self.inbox.put(None)
                return
            self.inbox.put(json.loads(body))

    def write(self, *messages: dict) -> None:
        self.process.stdin.write(b"".join(map(frame, messages)))
        self.process.stdin.flush()

    def tell(self, method: str, **params) -> None:
        self.write({"method": method, "params": params})

    def request(self, method: str, **params) -> dict:
        """A request with a fresh number, not sent yet."""
        self.last_id += 1
        return {"id": self.last_id, "method": method, "params": params}

    def _note(self, message: dict) -> None:
        if "method" not in message:
            assert message["id"] not in self.answers, f"two answers to one request: {message}"
            self.answers[message["id"]] = message
        elif "id" in message:
            if message["method"].endswith("/refresh"):
                self.refreshed.append(message["method"].split("/")[1])
            self.write({"id": message["id"], "result": None})
        elif message["method"] == "textDocument/publishDiagnostics":
            self.published.append(message["params"])
            self.diagnostics[path_of(message["params"]["uri"])] = message["params"]["diagnostics"]
        elif message["method"] == "$/progress":
            self.indexed += message["params"]["value"]["kind"] == "end"

    def until(self, reached: Callable[[], bool], what: str | Callable[[], str]) -> None:
        deadline = time.monotonic() + LIMIT
        while not reached():
            try:
                message = self.inbox.get(timeout=max(0.0, deadline - time.monotonic()))
            except queue.Empty:
                raise AssertionError(f"no {what if isinstance(what, str) else what()} within {LIMIT} s; {self.said()}") from None
            assert message is not None, f"the server ended before {what}; {self.said()}"
            self._note(message)

    def repeat(self, holds: Callable[[], bool], what: str) -> None:
        """Asks again and again, for work that the server does not announce."""
        deadline = time.monotonic() + LIMIT
        while not holds():
            assert time.monotonic() < deadline, f"no {what} within {LIMIT} s; {self.said()}"

    def said(self) -> str:
        self.errors.seek(0)
        return f"exit status {self.process.poll()}, stderr: {self.errors.read()[-4000:]}"

    def answer(self, request: dict) -> dict:
        self.until(lambda: request["id"] in self.answers, f"answer to {request['method']}")
        return self.answers.pop(request["id"])

    def reply(self, method: str, **params) -> dict:
        """The whole answer, which may be a refusal."""
        request = self.request(method, **params)
        self.write(request)
        return self.answer(request)

    def ask(self, method: str, **params):
        reply = self.reply(method, **params)
        assert "result" in reply, f"{method} was refused: {reply}"
        return reply["result"]

    # Documents

    def open(self, path: Path, text: str | None = None) -> None:
        self.texts[path] = path.read_text(encoding="utf-8") if text is None else text
        self.versions[path] = 1
        self.tell("textDocument/didOpen", textDocument={"uri": path.as_uri(), "languageId": "xray", "version": 1,
                                                        "text": self.texts[path]})

    def replace(self, path: Path, old: str, new: str) -> dict:
        """The message that replaces one place of a text, not sent yet."""
        text = self.texts[path]
        assert text.count(old) == 1, old
        at = text.index(old)
        self.texts[path] = text.replace(old, new)
        self.versions[path] += 1
        return {"method": "textDocument/didChange", "params": {
            "textDocument": {"uri": path.as_uri(), "version": self.versions[path]},
            "contentChanges": [{"range": {"start": position(text, at), "end": position(text, at + len(old))}, "text": new}]}}

    def edit(self, path: Path, old: str, new: str) -> None:
        self.write(self.replace(path, old, new))

    def close(self, path: Path) -> None:
        self.tell("textDocument/didClose", textDocument={"uri": path.as_uri()})

    def checked(self, path: Path, messages: list[str]) -> None:
        """Waits until the file has exactly the mistakes with these beginnings."""
        def reached() -> bool:
            found = self.diagnostics.get(path)
            return found is not None and len(found) == len(messages) and all(
                item["message"].startswith(message) for item, message in zip(found, messages))
        self.until(reached, lambda: f"diagnostics {messages} of {path.name}, last {self.diagnostics.get(path)}")

    # The end

    def ended(self) -> int:
        status = self.process.wait(timeout=LIMIT)
        self.reader.join(timeout=LIMIT)
        assert not self.reader.is_alive(), "another process holds the output of the server"
        return status

    def stop(self) -> int:
        assert self.ask("shutdown") is None
        self.tell("exit")
        return self.ended()

    def discard(self) -> None:
        """For the end of a test that failed."""
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait()
        self.process.stdin.close()
        self.process.stdout.close()
        self.errors.close()
