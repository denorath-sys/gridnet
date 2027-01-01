# SPDX-License-Identifier: GPL-3.0-only
"""GRIDNET-specific words layered on top of the core Forth VM: the 80x25
screen, keyboard input, and SEND-MSG, matching docs/firmware-arch.md's
"Forth VM" section and docs/protocol.md's Forth Application Protocol.

This is where the sandbox rules from those docs are actually enforced:

    Rule            Description                          Enforced by
    Address lock    App cannot change source address      no word sets vm.address at all
    Rate limit      Max 5 packets/second per app           SEND-MSG waits
    Message size    Max 206 bytes per message              SandboxViolation in _do_send
    Broadcast       Requires explicit permission            SandboxViolation in _do_send
    Screen          Limited to 80x25 character area        Screen.write() clips silently

Files are lists of lines in `vm.files`; each application has its own. On the
device they are on the flash chip (firmware/src/forth/files.c), which is what the
limits are for: how much there can be, and how often it can be written.

WAIT advances a virtual clock (vm.now), not a real one — this is a language
prototype validated by tests, not a real-time app host, and a virtual clock
makes the rate-limit window exact and instant to test (no real sleep()).
"""

from __future__ import annotations

import re
from collections import deque
from dataclasses import dataclass
from typing import Deque, Dict, List, Tuple

from .vm import FALSE, MAX_STACK, MAX_STRING, TRUE, ForthError, ForthVM, character, upper, wrap

SCREEN_WIDTH = 80
SCREEN_HEIGHT = 25

BROADCAST_ADDR = "FF.FF.FF.FF"  # matches docs/protocol.md's broadcast address
# What fits one packet (docs/protocol.md): 230 bytes less a 16-byte tag and
# the 8-byte name of the application, or for a broadcast less a signature and the sender's key.
MAX_MESSAGE_SIZE = 206
MAX_BROADCAST_SIZE = 134
RATE_LIMIT_MAX = 5
RATE_LIMIT_WINDOW = 1.0
MAX_WRITES = 1000  # to files at once, and in the long run one every so many ms
WRITE_EVERY = 5000
LINES_IN_A_PART = 16  # files take up room by that many lines
MAX_PARTS = 64


class SandboxViolation(ForthError):
    """A GRIDNET sandbox rule was violated (message size, or an unpermitted
    BROADCAST) — distinct from a plain ForthError so a host can
    tell "the app misbehaved" from "the app has a language bug"."""


@dataclass
class SentMessage:
    src: str
    dst: str
    payload: bytes
    timestamp: float


def readable(data: bytes) -> str:
    """What a message says. Anybody can send any bytes, so each one that belongs to
    no character becomes a question mark."""
    text, i = "", 0
    while i < len(data):
        for size in (1, 2, 3, 4):
            try:
                text += data[i : i + size].decode("utf-8")
                i += size
                break
            except UnicodeDecodeError:
                pass
        else:
            text += "?"
            i += 1
    return text


class Screen:
    def __init__(self) -> None:
        self._rows: List[List[str]] = self._blank()

    @staticmethod
    def _blank() -> List[List[str]]:
        return [[" "] * SCREEN_WIDTH for _ in range(SCREEN_HEIGHT)]

    def clear(self) -> None:
        self._rows = self._blank()

    def write(self, x: int, y: int, text: str) -> None:
        """Out-of-bounds writes are clipped, not errors — matches "Screen
        Limited to 80x25" being a hard boundary of the physical display, not
        something an app can be punished for touching."""
        if not 0 <= y < SCREEN_HEIGHT:
            return
        row = self._rows[y]
        for i, ch in enumerate(text):
            col = x + i
            if 0 <= col < SCREEN_WIDTH:
                row[col] = ch

    def render(self) -> str:
        return "\n".join("".join(row).rstrip() for row in self._rows)


class GridnetVM(ForthVM):
    def __init__(
        self,
        address: str = "00.00.00.00",
        allow_broadcast: bool = False,
        output=None,
        step_limit=None,
    ) -> None:
        super().__init__(output=output, step_limit=step_limit)
        self.address = address
        self.allow_broadcast = allow_broadcast
        self.now = 0.0
        self.screen = Screen()
        self.outbox: List[SentMessage] = []
        self.inbox: Deque[Tuple[str, bytes]] = deque()
        self._keyboard: Deque[int] = deque()
        self._send_times: List[float] = []
        self.files: Dict[str, List[str]] = {}
        self._written = 0
        self._register_gridnet_words()

    def feed_keys(self, keys: str) -> None:
        """Host-side API simulating a user typing — queues key codes for
        KEY/KEY? to consume, in order."""
        self._keyboard.extend(ord(ch) for ch in keys)

    def feed_message(self, src: str, payload: bytes) -> None:
        """Host-side API: a message for this application has arrived."""
        self.inbox.append((".".join(f"{int(part):02d}" for part in src.split(".")), payload))

    def _do_send(self, payload, dst) -> None:
        # A string is the general case (menu text, order details, ...); a
        # bare int is accepted too and treated as one character — e.g.
        # KEY's result sent directly: that character, in UTF-8.
        if isinstance(payload, str):
            payload = payload.encode("utf-8")
        elif isinstance(payload, int):
            payload = character(payload).encode("utf-8")
        else:
            raise SandboxViolation(
                f"SEND-MSG payload must be a string or int, got {type(payload).__name__}"
            )
        if not isinstance(dst, str) or dst != BROADCAST_ADDR and not (
            re.fullmatch(r"[0-9]{1,3}(\.[0-9]{1,3}){3}", dst) and all(int(p) < 256 for p in dst.split("."))
        ):
            raise ForthError(f"SEND-MSG: {dst!r} is not an address")
        size = len(payload)
        limit = MAX_BROADCAST_SIZE if dst == BROADCAST_ADDR else MAX_MESSAGE_SIZE
        if size > limit:
            raise SandboxViolation(f"message is {size} bytes, sandbox max is {limit}")
        if dst == BROADCAST_ADDR and not self.allow_broadcast:
            raise SandboxViolation("BROADCAST requires explicit permission (allow_broadcast)")

        # Too fast is no error, or six messages at once would be enough to end an
        # application that answers them. It waits.
        if len(self._send_times) == RATE_LIMIT_MAX:
            self.now = max(self.now, self._send_times.pop(0) + RATE_LIMIT_WINDOW)
        self._send_times.append(self.now)
        self.outbox.append(SentMessage(src=self.address, dst=dst, payload=payload, timestamp=self.now))

    def _register_gridnet_words(self) -> None:
        def word(name):
            def deco(fn):
                self.dictionary[name] = ("BUILTIN", fn)
                return fn

            return deco

        @word("WRITE")
        def _write(vm: "GridnetVM") -> None:
            s = vm.pop()
            y = vm.pop_number()
            x = vm.pop_number()
            if not isinstance(s, str):
                raise ForthError('WRITE expects a string on top of stack (did you mean S" ..."?)')
            vm.screen.write(x, y, s)

        @word("PAGE")
        def _page(vm: "GridnetVM") -> None:
            vm.screen.clear()

        @word("KEY")
        def _key(vm: "GridnetVM") -> None:
            if not vm._keyboard:
                raise ForthError("KEY: no input available")
            vm.push(vm._keyboard.popleft())

        @word("KEY?")
        def _key_q(vm: "GridnetVM") -> None:
            vm.push(TRUE if vm._keyboard else FALSE)

        @word("BROADCAST")
        def _broadcast(vm: "GridnetVM") -> None:
            vm.push(BROADCAST_ADDR)

        @word("WAIT")
        def _wait(vm: "GridnetVM") -> None:
            ms = vm.pop_number()
            if ms < 0:
                raise ForthError("WAIT for less than nothing")
            vm.now += ms / 1000.0

        @word("SEND-MSG")
        def _send_msg(vm: "GridnetVM") -> None:
            dst = vm.pop()
            payload = vm.pop()
            vm._do_send(payload, dst)

        @word("GET-MSG")
        def _get_msg(vm: "GridnetVM") -> None:
            if not vm.inbox:
                raise ForthError("GET-MSG: no message available")
            if len(vm.stack) > MAX_STACK - 2:
                raise ForthError("stack overflow")
            src, payload = vm.inbox.popleft()
            vm.push(readable(payload))
            vm.push(src)

        @word("MSG?")
        def _msg_q(vm: "GridnetVM") -> None:
            vm.push(TRUE if vm.inbox else FALSE)

        def pop_text(vm: "GridnetVM") -> str:
            text = vm.pop()
            if not isinstance(text, str):
                raise ForthError("a number where a text is needed")
            return text

        @word("LENGTH")
        def _length(vm: "GridnetVM") -> None:
            vm.push(len(pop_text(vm)))

        @word("CHAR-AT")
        def _char_at(vm: "GridnetVM") -> None:
            index = vm.pop_number()
            text = pop_text(vm)
            if not 0 <= index < len(text):
                raise ForthError(f"no character {index} in a text of {len(text)}")
            vm.push(ord(text[index]))

        def text(vm: "GridnetVM", value: str) -> None:
            if len(value.encode("utf-8")) > MAX_STRING:
                raise ForthError(f"text is longer than {MAX_STRING} bytes")
            vm.push(value)

        @word("JOIN")
        def _join(vm: "GridnetVM") -> None:
            second = pop_text(vm)
            text(vm, pop_text(vm) + second)

        @word("PART")
        def _part(vm: "GridnetVM") -> None:
            count, start = vm.pop_number(), vm.pop_number()
            whole = pop_text(vm)
            if count < 0 or start < 0:
                raise ForthError("PART from or of less than nothing")
            vm.push(whole[start : start + count])

        @word("POSITION")
        def _position(vm: "GridnetVM") -> None:
            wanted = pop_text(vm)
            vm.push(pop_text(vm).find(wanted))

        @word(">TEXT")
        def _to_text(vm: "GridnetVM") -> None:
            vm.push(str(vm.pop_number()))

        @word(">CHAR")
        def _to_char(vm: "GridnetVM") -> None:
            vm.push(character(vm.pop_number()))

        @word(">NUMBER")
        def _to_number(vm: "GridnetVM") -> None:
            digits = pop_text(vm)
            value = int(digits) if re.fullmatch(r"[+-]?[0-9]+", digits) else None
            good = value is not None and value == wrap(value)
            vm.push(value if good else 0)
            vm.push(TRUE if good else FALSE)

        def pop_file(vm: "GridnetVM") -> str:
            name = upper(pop_text(vm))
            if not re.fullmatch(r"[A-Z0-9-]{1,8}", name):
                raise ForthError(f"{name!r} is no name for a file")
            return name

        def count_write(vm: "GridnetVM") -> None:
            """Whoever writes too often has to wait: the flash chip wears out."""
            now = round(vm.now * 1000)
            vm._written = max(vm._written, now) + WRITE_EVERY
            now = max(now, vm._written - MAX_WRITES * WRITE_EVERY)
            vm.now = max(vm.now, now / 1000)

        @word("LINES")
        def _lines(vm: "GridnetVM") -> None:
            vm.push(len(vm.files.get(pop_file(vm), [])))

        @word("GET-LINE")
        def _get_line(vm: "GridnetVM") -> None:
            lines, index = vm.files.get(pop_file(vm), []), vm.pop_number()
            if not 0 <= index < len(lines):
                raise ForthError(f"no line {index}")
            vm.push(lines[index])

        @word("PUT-LINE")
        def _put_line(vm: "GridnetVM") -> None:
            name, index = pop_file(vm), vm.pop_number()
            line = pop_text(vm)
            lines = vm.files.get(name, [])
            if not 0 <= index <= len(lines):
                raise ForthError(f"no line {index}, and it is not the next one")
            count_write(vm)
            if index == len(lines):
                parts = sum(-(-len(f) // LINES_IN_A_PART) for f in vm.files.values())
                if index % LINES_IN_A_PART == 0 and parts >= MAX_PARTS:
                    raise ForthError("files are full")
                vm.files[name] = lines + [line]
            else:
                lines[index] = line

        @word("ERASE")
        def _erase(vm: "GridnetVM") -> None:
            name = pop_file(vm)
            count_write(vm)
            vm.files.pop(name, None)
