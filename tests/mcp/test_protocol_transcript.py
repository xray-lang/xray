#!/usr/bin/env python3
from __future__ import annotations

import argparse
import json
import queue
import subprocess
import threading
from pathlib import Path
from typing import Any


ERR_PARSE = -32700
ERR_INVALID_REQUEST = -32600
ERR_METHOD_NOT_FOUND = -32601
ERR_INVALID_PARAMS = -32602
ERR_NOT_INITIALIZED = -32002
ERR_ALREADY_INITIALIZED = -32003


class McpSession:
    def __init__(self, xray: Path, *, enable_runner: bool = False) -> None:
        cmd = [str(xray), "mcp-server"]
        if enable_runner:
            cmd.append("--enable-runner")
        self.proc = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="strict",
            bufsize=1,
        )
        if self.proc.stdin is None or self.proc.stdout is None or self.proc.stderr is None:
            raise RuntimeError("failed to open MCP server pipes")
        self._stdout: queue.Queue[str | None] = queue.Queue()
        self._stderr: list[str] = []
        self._stdout_thread = threading.Thread(target=self._read_stdout, daemon=True)
        self._stderr_thread = threading.Thread(target=self._read_stderr, daemon=True)
        self._stdout_thread.start()
        self._stderr_thread.start()

    def _read_stdout(self) -> None:
        assert self.proc.stdout is not None
        for line in self.proc.stdout:
            self._stdout.put(line)
        self._stdout.put(None)

    def _read_stderr(self) -> None:
        assert self.proc.stderr is not None
        for line in self.proc.stderr:
            self._stderr.append(line)

    def send(self, message: dict[str, Any]) -> None:
        assert self.proc.stdin is not None
        self.proc.stdin.write(json.dumps(message, separators=(",", ":")) + "\n")
        self.proc.stdin.flush()

    def send_raw(self, line: str) -> None:
        assert self.proc.stdin is not None
        self.proc.stdin.write(line)
        self.proc.stdin.flush()

    def recv(self, timeout: float = 5.0) -> dict[str, Any]:
        try:
            line = self._stdout.get(timeout=timeout)
        except queue.Empty as exc:
            raise AssertionError(f"timed out waiting for response; stderr={self.stderr_text()}") from exc
        if line is None:
            raise AssertionError(f"server closed stdout; stderr={self.stderr_text()}")
        try:
            return json.loads(line)
        except json.JSONDecodeError as exc:
            raise AssertionError(f"stdout line is not JSON: {line!r}; stderr={self.stderr_text()}") from exc

    def close(self) -> None:
        if self.proc.stdin is not None:
            try:
                self.proc.stdin.close()
            except BrokenPipeError:
                pass
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait(timeout=5)
        self._stdout_thread.join(timeout=1)
        self._stderr_thread.join(timeout=1)
        if self.proc.returncode != 0:
            raise AssertionError(f"MCP server exited with {self.proc.returncode}; stderr={self.stderr_text()}")

    def stderr_text(self) -> str:
        return "".join(self._stderr)[-4000:]


def request(method: str, req_id: int, params: dict[str, Any] | None = None) -> dict[str, Any]:
    msg: dict[str, Any] = {"jsonrpc": "2.0", "id": req_id, "method": method}
    if params is not None:
        msg["params"] = params
    return msg


def notification(method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
    msg: dict[str, Any] = {"jsonrpc": "2.0", "method": method}
    if params is not None:
        msg["params"] = params
    return msg


def assert_error(response: dict[str, Any], req_id: int | None, code: int) -> None:
    assert response.get("id") == req_id, response
    err = response.get("error")
    assert isinstance(err, dict), response
    assert err.get("code") == code, response


def initialize(session: McpSession, req_id: int = 1) -> dict[str, Any]:
    session.send(
        request(
            "initialize",
            req_id,
            {
                "protocolVersion": "2025-03-26",
                "capabilities": {},
                "clientInfo": {"name": "xray-test", "version": "1.0"},
            },
        )
    )
    response = session.recv()
    assert response.get("id") == req_id, response
    result = response.get("result")
    assert isinstance(result, dict), response
    assert result.get("protocolVersion") == "2025-03-26", response
    return response


def mark_initialized(session: McpSession) -> None:
    session.send(notification("notifications/initialized"))


def test_lifecycle_and_tools_list(xray: Path) -> None:
    session = McpSession(xray)
    try:
        initialize(session, 1)
        session.send(request("tools/list", 2, {}))
        assert_error(session.recv(), 2, ERR_NOT_INITIALIZED)

        mark_initialized(session)
        session.send(request("tools/list", 3, {}))
        response = session.recv()
        assert response.get("id") == 3, response
        tools = response["result"]["tools"]
        names = [tool["name"] for tool in tools]
        assert "xray_analyze" in names, names
        assert "xray_run" not in names, names

        session.send(request("initialize", 4, {}))
        assert_error(session.recv(), 4, ERR_ALREADY_INITIALIZED)
    finally:
        session.close()


def test_unknown_request_and_notification(xray: Path) -> None:
    session = McpSession(xray)
    try:
        initialize(session, 1)
        mark_initialized(session)

        session.send(request("xray/unknown", 2, {}))
        assert_error(session.recv(), 2, ERR_METHOD_NOT_FOUND)

        session.send(notification("xray/unknown"))
        session.send(request("ping", 3, {}))
        response = session.recv()
        assert response.get("id") == 3, response
        assert response.get("result") == {}, response
    finally:
        session.close()


def test_parse_error_and_content_length_line(xray: Path) -> None:
    session = McpSession(xray)
    try:
        session.send_raw("{not json}\n")
        assert_error(session.recv(), None, ERR_PARSE)

        session.send_raw("Content-Length: 2\n")
        assert_error(session.recv(), None, ERR_PARSE)
    finally:
        session.close()


def test_oversized_line_does_not_close_server(xray: Path) -> None:
    session = McpSession(xray)
    try:
        session.send_raw("x" * (16 * 1024 * 1024 + 32) + "\n")
        assert_error(session.recv(timeout=20.0), None, ERR_INVALID_REQUEST)

        initialize(session, 1)
        mark_initialized(session)
        session.send(request("ping", 2, {}))
        response = session.recv()
        assert response.get("id") == 2, response
        assert response.get("result") == {}, response
    finally:
        session.close()


def test_stdin_eof_stops_server_cleanly(xray: Path) -> None:
    session = McpSession(xray)
    try:
        initialize(session, 1)
        mark_initialized(session)
        session.send(request("ping", 2, {}))
        response = session.recv()
        assert response.get("id") == 2, response
        assert response.get("result") == {}, response
        assert session.proc.stdin is not None
        session.proc.stdin.close()
        try:
            session.proc.wait(timeout=5)
        except subprocess.TimeoutExpired as exc:
            session.proc.kill()
            session.proc.wait(timeout=5)
            raise AssertionError(
                f"stdin EOF did not stop MCP server; stderr={session.stderr_text()}"
            ) from exc
        session._stdout_thread.join(timeout=1)
        session._stderr_thread.join(timeout=1)
        assert session.proc.returncode == 0, session.stderr_text()
        assert "stdin closed, shutting down" in session.stderr_text(), session.stderr_text()
        assert "MCP server stopped" in session.stderr_text(), session.stderr_text()
    finally:
        session.close()


def test_runner_stdout_is_protocol_isolated(xray: Path) -> None:
    session = McpSession(xray, enable_runner=True)
    try:
        initialize(session, 1)
        mark_initialized(session)
        session.send(
            request(
                "tools/call",
                2,
                {
                    "name": "xray_run",
                    "arguments": {
                        "code": "print(\"runner-out\")\n",
                        "moduleId": "mcp-transcript-run",
                        "timeoutMs": 1000,
                    },
                },
            )
        )
        response = session.recv()
        assert response.get("id") == 2, response
        result = response.get("result")
        assert isinstance(result, dict), response
        assert result.get("isError") in (False, None), response
        structured = result.get("structuredContent")
        assert isinstance(structured, dict), response
        assert structured.get("ok") is True, response
        assert structured.get("stdout") == "runner-out\n", response
    finally:
        session.close()


def test_resources_and_prompts_protocol_paths(xray: Path) -> None:
    session = McpSession(xray)
    try:
        initialize(session, 1)
        mark_initialized(session)

        session.send(request("resources/templates/list", 2, {}))
        templates_response = session.recv()
        assert templates_response.get("id") == 2, templates_response
        templates = templates_response["result"]["resourceTemplates"]
        uri_templates = [template["uriTemplate"] for template in templates]
        assert "xray://spec/topic/{name}" in uri_templates, uri_templates
        assert "xray://stdlib/{module}" in uri_templates, uri_templates

        session.send(request("prompts/list", 3, {}))
        prompts_response = session.recv()
        assert prompts_response.get("id") == 3, prompts_response
        prompts = prompts_response["result"]["prompts"]
        prompt_names = [prompt["name"] for prompt in prompts]
        assert "code-review" in prompt_names, prompt_names

        session.send(
            request(
                "prompts/get",
                4,
                {
                    "name": "code-review",
                    "arguments": {"code": "var x = 1\nprint(x)\n"},
                },
            )
        )
        prompt_response = session.recv()
        assert prompt_response.get("id") == 4, prompt_response
        prompt_result = prompt_response.get("result")
        assert isinstance(prompt_result, dict), prompt_response
        messages = prompt_result.get("messages")
        assert isinstance(messages, list), prompt_response
        assert len(messages) == 1, f"expected single merged message, got {len(messages)}"
    finally:
        session.close()


def test_resources_read_protocol_paths(xray: Path) -> None:
    session = McpSession(xray)
    try:
        initialize(session, 1)
        mark_initialized(session)

        session.send(request("resources/read", 2, {"uri": "xray://spec/cheatsheet"}))
        static_response = session.recv()
        assert static_response.get("id") == 2, static_response
        static_contents = static_response["result"]["contents"]
        assert isinstance(static_contents, list), static_response
        assert static_contents[0]["uri"] == "xray://spec/cheatsheet", static_response
        assert isinstance(static_contents[0].get("text"), str), static_response

        session.send(request("resources/read", 5, {"uri": "xray://stdlib/modules"}))
        modules_response = session.recv()
        assert modules_response.get("id") == 5, modules_response
        modules_text = modules_response["result"]["contents"][0].get("text", "")
        assert "| `json` |" not in modules_text, modules_response
        assert "JSON.parse<T>()" in modules_text, modules_response

        session.send(request("resources/read", 3, {"uri": "xray://spec/topic/class"}))
        topic_response = session.recv()
        assert topic_response.get("id") == 3, topic_response
        topic_contents = topic_response["result"]["contents"]
        assert isinstance(topic_contents, list), topic_response
        assert topic_contents[0]["uri"] == "xray://spec/topic/class", topic_response
        assert "class" in topic_contents[0].get("text", "").lower(), topic_response

        session.send(request("resources/read", 4, {"uri": "xray://stdlib/json"}))
        stdlib_response = session.recv()
        assert stdlib_response.get("id") == 4, stdlib_response
        stdlib_contents = stdlib_response["result"]["contents"]
        assert isinstance(stdlib_contents, list), stdlib_response
        assert stdlib_contents[0]["uri"] == "xray://stdlib/json", stdlib_response
        stdlib_text = stdlib_contents[0].get("text", "")
        assert "JSON.parse" in stdlib_text, stdlib_response
        assert "import json" not in stdlib_text, stdlib_response
    finally:
        session.close()


def test_prompts_get_error_protocol_paths(xray: Path) -> None:
    session = McpSession(xray)
    try:
        initialize(session, 1)
        mark_initialized(session)

        session.send(request("prompts/get", 2, {}))
        assert_error(session.recv(), 2, ERR_INVALID_PARAMS)

        session.send(request("prompts/get", 3, {"name": "nonexistent-prompt"}))
        assert_error(session.recv(), 3, ERR_INVALID_PARAMS)
    finally:
        session.close()


def test_mixed_ndjson_request_notification_and_error(xray: Path) -> None:
    session = McpSession(xray)
    try:
        initialize(session, 1)
        mark_initialized(session)

        session.send(request("ping", 2, {}))
        session.send(notification("xray/unknown"))
        session.send(request("xray/unknown", 3, {}))
        session.send(request("tools/list", 4, {}))

        ping_response = session.recv()
        assert ping_response.get("id") == 2, ping_response
        assert ping_response.get("result") == {}, ping_response

        unknown_response = session.recv()
        assert_error(unknown_response, 3, ERR_METHOD_NOT_FOUND)

        tools_response = session.recv()
        assert tools_response.get("id") == 4, tools_response
        assert isinstance(tools_response.get("result"), dict), tools_response
    finally:
        session.close()


def test_tools_call_invalid_params_and_structured_content(xray: Path) -> None:
    session = McpSession(xray)
    try:
        initialize(session, 1)
        mark_initialized(session)

        session.send(
            request(
                "tools/call",
                2,
                {
                    "name": "xray_format",
                    "arguments": {"indentSize": 2},
                },
            )
        )
        assert_error(session.recv(), 2, ERR_INVALID_PARAMS)

        session.send(
            request(
                "tools/call",
                3,
                {
                    "name": "xray_format",
                    "arguments": {"code": "var x=1\nprint(x)\n", "indentSize": 2},
                },
            )
        )
        response = session.recv()
        assert response.get("id") == 3, response
        result = response.get("result")
        assert isinstance(result, dict), response
        assert result.get("isError") in (False, None), response
        structured = result.get("structuredContent")
        assert isinstance(structured, dict), response
        assert isinstance(structured.get("formattedCode"), str), response
        assert structured.get("indentSize") == 2, response
    finally:
        session.close()


def test_runner_channel_values_and_pending_cancel(xray: Path) -> None:
    cases = [
        ("const ch=Channel<i64>(1)\nch.send(42)\nprint(ch.recvOr(0))\n", "42\n"),
        ("fn send(ch:Channel<i64>)->() { ch.send(42) }\n"
         "fn main()->i64 { const ch=Channel<i64>(); const task=go send(ch); "
         "const n=ch.recvOr(0); await task; return n }\nprint(main())\n", "42\n"),
        ("fn send(ch:Channel<i64>)->i64 { ch.send(42); return -1 }\n"
         "fn main()->i64 { const ch=Channel<i64>(); ch.close(); const task=go send(ch); "
         "try { return await task } catch(e:SendResult) { return match(e) { "
         "SendResult.Sent => -1, SendResult.Full => -2, SendResult.Timeout => -3, "
         "SendResult.Closed => 64, } } }\nprint(main())\n", "64\n"),
        ("fn tick(counter:Atomic<i64>) { counter.add(1) }\n"
         "const counter=Atomic<i64>(0)\nconst ch=Channel<()>(1)\n"
         "ch.send(tick(counter))\nch.recvOr(tick(counter))\nprint(counter.load())\n", "2\n"),
    ]
    session = McpSession(xray, enable_runner=True)
    try:
        initialize(session, 1)
        mark_initialized(session)
        for req_id, (code, expected) in enumerate(cases, 2):
            session.send(request("tools/call", req_id, {
                "name": "xray_run", "arguments": {"code": code, "moduleId": "mcp-channel-transcript"},
            }))
            response = session.recv()
            assert response.get("id") == req_id, response
            result = response.get("result", {})
            value = result.get("structuredContent", {})
            assert result.get("isError") in (False, None), response
            assert value.get("ok") is True and value.get("sourceStatus") == 0, response
            assert value.get("runtimeStatus") == 1 and value.get("stdout") == expected, response
            assert value.get("timedOut") is False and value.get("outputBytes") == len(expected), response
        session.send(request("tools/call", 6, {
            "name": "xray_run", "arguments": {"code": "const ch=Channel<i64>()\nvar value=ch.recv()\n",
                "moduleId": "mcp-channel-transcript", "timeoutMs": 1000},
        }))
        response = session.recv()
        result = response.get("result", {})
        value = result.get("structuredContent", {})
        assert response.get("id") == 6 and result.get("isError") is True, response
        assert value.get("sourceStatus") == 0 and value.get("runtimeStatus") == 4, response
        assert value.get("timedOut") is True and value.get("stdout") == "", response
        session.send(request("tools/call", 7, {
            "name": "xray_run", "arguments": {"code": "import prelude\n", "moduleId": "mcp-channel-transcript"},
        }))
        response = session.recv()
        value = response.get("result", {}).get("structuredContent", {})
        assert response.get("id") == 7 and response.get("result", {}).get("isError") is True, response
        assert value.get("sourceStatus") == 1 and value.get("outputBytes") == 0, response
        session.send(request("tools/call", 8, {
            "name": "xray_run", "arguments": {"code": "print(42)\n", "moduleId": "mcp-channel-transcript"},
        }))
        response = session.recv()
        value = response.get("result", {}).get("structuredContent", {})
        assert response.get("id") == 8 and value.get("ok") is True and value.get("stdout") == "42\n", response
    finally:
        session.close()


def test_runner_timed_channel_and_request_deadline(xray: Path) -> None:
    code = 'fn sent(result:SendResult)->i64 { return match(result) { SendResult.Sent => 1, SendResult.Full => -1, SendResult.Timeout => -2, SendResult.Closed => -3, } }\nfn take(ch:Channel<i64>)->i64 { return match(ch.recvTimeout(5)) { Recv.Value { value:item } => item, Recv.Empty => -1, Recv.Timeout => -2, Recv.Closed => -3, } }\nfn tick(counter:Atomic<i64>) { counter.add(1) }\nfn main()->i64 {\n const buffered=Channel<i64>(1)\n const sentValue=sent(buffered.sendTimeout(42,0))\n const received=take(buffered)\n const expired=take(buffered)\n const child=await go take(Channel<i64>())\n const counter=Atomic<i64>(0)\n const unit=Channel<()>()\n const unitExpired=sent(unit.sendTimeout(tick(counter),5))\n return sentValue*10000+received*100+expired*10+child+unitExpired+counter.load()\n}\nprint(main())\n'
    session = McpSession(xray, enable_runner=True)
    try:
        initialize(session, 1)
        mark_initialized(session)
        cases = [(code, None, "14177\n"),
                 ("const ch=Channel<i64>()\nvar value=ch.recvTimeout(5000)\n", 1000, ""),
                 ("print(42)\n", None, "42\n")]
        for req_id, (source, timeout, expected) in enumerate(cases, 2):
            arguments = {"code": source, "moduleId": "mcp-timed-channel"}
            if timeout is not None:
                arguments["timeoutMs"] = timeout
            session.send(request("tools/call", req_id, {"name": "xray_run", "arguments": arguments}))
            response = session.recv()
            assert response.get("id") == req_id, response
            result = response.get("result", {})
            value = result.get("structuredContent", {})
            assert value.get("sourceStatus") == 0 and value.get("stdout") == expected, response
            assert value.get("outputBytes") == len(expected), response
            if timeout is None:
                assert result.get("isError") in (False, None) and value.get("ok") is True, response
                assert value.get("runtimeStatus") == 1 and value.get("timedOut") is False, response
            else:
                assert result.get("isError") is True and value.get("runtimeStatus") == 4, response
                assert value.get("timedOut") is True, response
    finally:
        session.close()


def test_runner_owned_task_results_and_output(xray: Path) -> None:
    cases = [
        ("fn worker()->Array<i64> { Coro.yield(); return [10,20] }\n"
         "fn main()->i64 { const task=go worker(); var first=await task; first[0]=99; "
         "const second=await task; return second[0] }\nprint(main())\n", "10\n", None),
        ('fn worker()->Array<Array<string>> { Coro.yield(); return [["owned"]] }\n'
         'fn main()->string { const task=go worker(); var first=await task; first[0][0]="changed"; '
         'const second=await task; return second[0][0] }\nprint(main())\n', "owned\n", None),
        ('fn worker()->(i64,string) { Coro.yield(); return (42,"owned") }\n'
         "fn main()->i64 { const task=go worker(); const first=await task; "
         "const second=await task; return second[0] }\nprint(main())\n", "42\n", None),
        ("fn leaf()->i64 { Coro.yield(); return 42 }\n"
         "fn worker()->Task<i64> { Coro.yield(); return go leaf() }\n"
         "fn main()->i64 { const outer=go worker(); const inner=await outer; "
         "return await inner }\nprint(main())\n", "42\n", None),
        ('print("A\\0拥有")\n', "A\0拥有\n", None),
        ('print("ABCDEFGHIJKLMNOPQRSTUVWXYZ")\n', "ABCDEFGHIJ", 10),
        ('print("recovered")\n', "recovered\n", None),
    ]
    session = McpSession(xray, enable_runner=True)
    try:
        initialize(session, 1)
        mark_initialized(session)
        for req_id, (code, expected, output_limit) in enumerate(cases, 2):
            arguments = {"code": code, "moduleId": "mcp-owned-task-results"}
            if output_limit is not None:
                arguments["outputLimit"] = output_limit
            session.send(request("tools/call", req_id, {"name": "xray_run", "arguments": arguments}))
            response = session.recv()
            assert response.get("jsonrpc") == "2.0" and response.get("id") == req_id, response
            assert "error" not in response, response
            result = response.get("result", {})
            value = result.get("structuredContent", {})
            assert result.get("isError") in (False, None) and value.get("ok") is True, response
            assert value.get("sourceStatus") == 0 and value.get("runtimeStatus") == 1, response
            assert value.get("exitCode") == 0 and value.get("timedOut") is False, response
            assert value.get("stdout") == expected, response
            assert value.get("outputBytes") == len(expected.encode("utf-8")), response
            assert value.get("truncated") is (output_limit is not None), response
    finally:
        session.close()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--xray", required=True, type=Path)
    args = parser.parse_args()

    tests = [
        test_lifecycle_and_tools_list,
        test_unknown_request_and_notification,
        test_parse_error_and_content_length_line,
        test_oversized_line_does_not_close_server,
        test_stdin_eof_stops_server_cleanly,
        test_runner_stdout_is_protocol_isolated,
        test_resources_and_prompts_protocol_paths,
        test_resources_read_protocol_paths,
        test_prompts_get_error_protocol_paths,
        test_mixed_ndjson_request_notification_and_error,
        test_tools_call_invalid_params_and_structured_content,
        test_runner_channel_values_and_pending_cancel,
        test_runner_timed_channel_and_request_deadline,
        test_runner_owned_task_results_and_output,
    ]
    for test in tests:
        test(args.xray)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
