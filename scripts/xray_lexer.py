"""Tokens of Xray source text, for scripts that read declarations."""

from __future__ import annotations

from dataclasses import dataclass


@dataclass(frozen=True)
class Token:
    kind: str
    spelling: str
    start: int
    end: int
    line: int


def _identifier_start(char: str) -> bool:
    return char == "_" or char.isalpha() or ord(char) >= 0x80


def _identifier_continue(char: str) -> bool:
    return char == "_" or char.isalnum() or ord(char) >= 0x80


class XrayLexer:
    """Splits a source text into tokens; an interpolation in a string gives tokens too."""

    def __init__(self, source: str):
        self.source = source
        self.index = 0
        self.line = 1
        self.tokens: list[Token] = []

    def scan(self) -> list[Token]:
        self._scan_tokens(stop_at_interpolation_end=False)
        return self.tokens

    def _error(self, start: int, line: int, message: str) -> None:
        self.tokens.append(Token("error", message, start, self.index, line))

    def _advance_newline(self) -> None:
        self.line += 1
        self.index += 1

    def _skip_line_comment(self) -> None:
        end = self.source.find("\n", self.index + 2)
        self.index = len(self.source) if end < 0 else end

    def _skip_block_comment(self) -> None:
        start = self.index
        start_line = self.line
        depth = 1
        self.index += 2
        while self.index < len(self.source) and depth:
            if self.source.startswith("/*", self.index):
                depth += 1
                self.index += 2
            elif self.source.startswith("*/", self.index):
                depth -= 1
                self.index += 2
            elif self.source[self.index] == "\n":
                self._advance_newline()
            else:
                self.index += 1
        if depth:
            self._error(start, start_line, "unterminated block comment")

    def _quoted_prefix(self) -> tuple[int, str, bool] | None:
        source = self.source
        index = self.index
        if source.startswith('br"', index):
            return 2, "bytes", True
        if source.startswith('cr"', index):
            return 2, "c-bytes", True
        if source.startswith('r"', index):
            return 1, "string", True
        if source.startswith('b"', index):
            return 1, "bytes", False
        if source.startswith('c"', index):
            return 1, "c-bytes", False
        if source.startswith('"', index):
            return 0, "string", False
        return None

    def _scan_rune(self) -> None:
        start = self.index
        start_line = self.line
        self.index += 1
        while self.index < len(self.source):
            char = self.source[self.index]
            if char == "\\":
                self.index = min(self.index + 2, len(self.source))
            elif char == "'":
                self.index += 1
                return
            elif char in "\r\n":
                self._error(start, start_line, "newline in rune literal")
                return
            else:
                self.index += 1
        self._error(start, start_line, "unterminated rune literal")

    def _scan_backtick(self) -> None:
        start = self.index
        start_line = self.line
        self.index += 1
        while self.index < len(self.source):
            char = self.source[self.index]
            if char == "\\":
                self.index = min(self.index + 2, len(self.source))
            elif char == "`":
                self.index += 1
                return
            elif char == "\n":
                self._advance_newline()
            else:
                self.index += 1
        self._error(start, start_line, "unterminated backtick literal")

    def _scan_quoted(self, prefix_length: int, kind: str, raw: bool) -> None:
        start = self.index
        start_line = self.line
        self.index += prefix_length
        quote_start = self.index
        self.index += 1
        quote_count = 1
        while self.index < len(self.source) and self.source[self.index] == '"':
            quote_count += 1
            self.index += 1
        if quote_count == 2:
            self.tokens.append(Token("string", self.source[start:self.index], start, self.index,
                                     start_line))
            return

        has_interpolation = False
        if quote_count >= 3:
            if self.index >= len(self.source) or self.source[self.index] not in "\r\n":
                self._error(start, start_line,
                            "block quoted literal opener is not followed by newline")
                return
            if self.source.startswith("\r\n", self.index):
                self.index += 2
                self.line += 1
            else:
                self._advance_newline()
            while self.index < len(self.source):
                line_start = self.index == 0 or self.source[self.index - 1] == "\n"
                if line_start:
                    probe = self.index
                    while probe < len(self.source) and self.source[probe] in " \t":
                        probe += 1
                    if self.source.startswith('"' * quote_count, probe):
                        after = probe + quote_count
                        if after == len(self.source) or self.source[after] in "\r\n":
                            self.index = after
                            if not has_interpolation:
                                self.tokens.append(Token("string", self.source[start:self.index],
                                                         start, self.index, start_line))
                            return
                        self.index = after
                        self._error(start, start_line,
                                    "block quoted literal closer has trailing tokens")
                        return
                if kind == "string" and self.source.startswith("${", self.index):
                    has_interpolation = True
                    self.index += 2
                    self._scan_tokens(stop_at_interpolation_end=True)
                    continue
                char = self.source[self.index]
                if char == "\\" and not raw:
                    self.index = min(self.index + 2, len(self.source))
                elif char == "\n":
                    self._advance_newline()
                else:
                    self.index += 1
            self._error(start, start_line, "unterminated block quoted literal")
            return

        while self.index < len(self.source):
            char = self.source[self.index]
            if char == '"':
                self.index += 1
                if not has_interpolation:
                    self.tokens.append(Token("string", self.source[start:self.index], start,
                                             self.index, start_line))
                return
            if char in "\r\n":
                self._error(start, start_line, "newline in inline quoted literal")
                return
            if char == "\\" and not raw:
                self.index = min(self.index + 2, len(self.source))
                continue
            if kind == "string" and self.source.startswith("${", self.index):
                has_interpolation = True
                self.index += 2
                self._scan_tokens(stop_at_interpolation_end=True)
                continue
            self.index += 1
        self._error(start, start_line, f"unterminated quoted literal at offset {quote_start}")

    def _scan_tokens(self, stop_at_interpolation_end: bool) -> None:
        interpolation_braces = 0
        while self.index < len(self.source):
            char = self.source[self.index]
            if stop_at_interpolation_end and char == "}" and interpolation_braces == 0:
                self.index += 1
                return
            if char in " \t\r":
                self.index += 1
                continue
            if char == "\n":
                self._advance_newline()
                continue
            if self.source.startswith("//", self.index):
                self._skip_line_comment()
                continue
            if self.source.startswith("/*", self.index):
                self._skip_block_comment()
                continue
            quoted = self._quoted_prefix()
            if quoted is not None:
                self._scan_quoted(*quoted)
                continue
            if char == "'":
                self._scan_rune()
                continue
            if char == "`":
                self._scan_backtick()
                continue
            if _identifier_start(char):
                start = self.index
                start_line = self.line
                self.index += 1
                while self.index < len(self.source) and _identifier_continue(
                    self.source[self.index]
                ):
                    self.index += 1
                self.tokens.append(Token("identifier", self.source[start:self.index], start,
                                         self.index, start_line))
                continue
            if self.source.startswith("->", self.index):
                self.tokens.append(Token("punctuation", "->", self.index, self.index + 2,
                                         self.line))
                self.index += 2
                continue
            self.tokens.append(Token("punctuation", char, self.index, self.index + 1,
                                     self.line))
            if stop_at_interpolation_end:
                if char == "{":
                    interpolation_braces += 1
                elif char == "}":
                    interpolation_braces -= 1
            self.index += 1
        if stop_at_interpolation_end:
            self._error(self.index, self.line, "unterminated quoted interpolation")


def lex(source: str) -> list[Token]:
    return XrayLexer(source).scan()


def matching_pairs(tokens: list[Token], opening: str, closing: str) -> dict[int, int]:
    pairs: dict[int, int] = {}
    stack: list[int] = []
    for index, token in enumerate(tokens):
        if token.spelling == opening:
            stack.append(index)
        elif token.spelling == closing and stack:
            pairs[stack.pop()] = index
    return pairs


def split_payload_fields(tokens: list[Token], begin: int, end: int) -> list[list[Token]]:
    fields: list[list[Token]] = []
    current: list[Token] = []
    stack: list[str] = []
    closing = {"(": ")", "[": "]", "{": "}", "<": ">"}
    for token in tokens[begin:end]:
        spelling = token.spelling
        if spelling in closing:
            stack.append(closing[spelling])
        elif stack and spelling == stack[-1]:
            stack.pop()
        if spelling == "," and not stack:
            if current:
                fields.append(current)
            current = []
        else:
            current.append(token)
    if current:
        fields.append(current)
    return fields
