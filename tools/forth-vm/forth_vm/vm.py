# SPDX-License-Identifier: GPL-3.0-only
"""Core Forth interpreter.

Design notes (deviations from a "real" Forth, chosen because this is a
language-semantics prototype, not a from-scratch embedded VM implementation):

- Colon definitions compile to a nested list of ops (e.g. an IF compiles to
  `('IF', true_branch, false_branch)` holding its own sub-lists), not linear
  threaded code with branch/jump offsets. Real Forth (and firmware/src/forth) uses the latter for compactness — a flat instruction stream
  is far cheaper on ~2KB RAM than a tree of Python lists. The nested form is
  easier to get right and to test, which matters more here: this prototype's
  job is pinning down word behavior and the sandbox model, not the compiled
  bytecode layout.
- Word calls are resolved by dictionary lookup at *execution* time, not bound
  at *compile* time. Real Forth binds a word to whatever definition of that
  name existed at compile time, so redefining a word later doesn't change
  already-compiled callers. Here, redefinition affects every caller
  immediately. Simpler to implement; matters only if a program redefines a
  word after using it, which the sandboxed app model this is prototyping
  doesn't really do.
- Booleans follow the ANS Forth convention: TRUE is -1 (all bits set), FALSE
  is 0 — not Python's True/False — so AND/OR/XOR/INVERT double as both
  logical and bitwise operators, same as real Forth.
- Numbers are 32 bits wide and wrap around, names have at most 31 bytes, and
  stack, calls, loops and nesting have the limits of the firmware's VM
  (firmware/src/forth), which is held to this one: same program, same result.
"""

from __future__ import annotations

import re
from typing import Iterator, List, Optional, Tuple, Union

Token = Tuple[str, str]  # ("WORD", text), ("STR", text), or ("STRLIT", text)

TRUE = -1
FALSE = 0

MAX_STACK = 64
MAX_CALLS = 64
MAX_LOOPS = 16
MAX_NESTING = 16
MAX_NAME = 31
MAX_STRING = 255
MAX_CELLS = 22900  # about what 128 KB have room for, without any program

CONTROL_WORDS = {"IF", "ELSE", "THEN", "BEGIN", "UNTIL", "WHILE", "REPEAT", "AGAIN", "DO", "LOOP"}


class ForthError(Exception):
    pass


class StepLimitExceeded(ForthError):
    """Raised when a VM constructed with step_limit=N executes more than N
    ops without finishing — the safety valve a real sandboxed VM needs
    against a runaway BEGIN...AGAIN or buggy loop. docs/firmware-arch.md's
    sandbox table covers rate limiting, message size, filesystem isolation,
    and screen bounds, but nothing about CPU/step budget — this is the gap
    that fills, at the language level (a real embedded VM would likely also
    want a watchdog timer at the RTOS level)."""


def upper(text: str) -> str:
    """Capitals, for the letters A to Z only: the terminal has no Unicode tables."""
    return "".join(chr(ord(c) - 32) if "a" <= c <= "z" else c for c in text)


def _is_space(char: str) -> bool:
    return char in " \t\n\v\f\r"


def _string(text: str) -> str:
    if len(text.encode("utf-8")) > MAX_STRING:
        raise ForthError(f"string is longer than {MAX_STRING} bytes")
    return text


def wrap(value: int) -> int:
    return (value + 2**31) % 2**32 - 2**31


def tokenize(text: str) -> Iterator[Token]:
    i, n = 0, len(text)
    while i < n:
        while i < n and _is_space(text[i]):
            i += 1
        if i >= n:
            return
        if text[i] == "(":
            close = text.find(")", i)
            if close == -1:
                raise ForthError("unterminated ( comment )")
            i = close + 1
            continue
        if text[i] == "\\" and (i + 1 >= n or _is_space(text[i + 1])):
            newline = text.find("\n", i)
            i = n if newline == -1 else newline + 1
            continue
        if text[i : i + 2] == '."':
            start = i + 2
            if start < n and text[start] == " ":
                start += 1  # the delimiter space after ." is not part of the string
            close = text.find('"', start)
            if close == -1:
                raise ForthError('unterminated ." string"')
            yield ("STR", _string(text[start:close]))
            i = close + 1
            continue
        if text[i : i + 2].upper() == 'S"':
            start = i + 2
            if start < n and text[start] == " ":
                start += 1  # the delimiter space after S" is not part of the string
            close = text.find('"', start)
            if close == -1:
                raise ForthError('unterminated S" string"')
            yield ("STRLIT", _string(text[start:close]))
            i = close + 1
            continue
        j = i
        while j < n and not _is_space(text[j]):
            j += 1
        if len(text[i:j].encode("utf-8")) > MAX_NAME:
            raise ForthError(f"word is longer than {MAX_NAME} bytes")
        yield ("WORD", text[i:j])
        i = j


def _parse_number(token: str):
    if not re.fullmatch(r"[+-]?[0-9]+", token):
        return None
    value = int(token)
    if value != wrap(value):
        raise ForthError(f"{token} does not fit in 32 bits")
    return value


def character(code: int) -> str:
    if not 0 <= code <= 0x10FFFF or 0xD800 <= code < 0xE000:
        raise ForthError(f"{code} is not a character")
    return chr(code)


Op = Union[Tuple[str, ...], object]


class ForthVM:
    def __init__(self, output=None, step_limit: Optional[int] = None) -> None:
        self.stack: List[object] = []
        self.memory: List[object] = []
        self.dictionary: dict = {}
        self.loop_stack: List[int] = []
        self._calls = 0
        self._nesting = 0
        self._output = output if output is not None else []
        self.step_limit = step_limit
        self._steps = 0
        self._register_builtins()

    # ------------------------------------------------------------------ #
    # Public API
    # ------------------------------------------------------------------ #

    def run(self, text: str) -> None:
        tokens = tokenize(text)
        try:
            self._interpret(tokens)
        except ForthError:
            self.stack.clear()
            self._calls = 0
            raise

    @property
    def output(self) -> str:
        return "".join(self._output)

    def clear_output(self) -> None:
        self._output.clear()

    def pop(self):
        if not self.stack:
            raise ForthError("stack underflow")
        return self.stack.pop()

    def pop_number(self) -> int:
        value = self.pop()
        if not isinstance(value, int):
            raise ForthError("a string where a number is needed")
        return value

    def cell(self) -> int:
        addr = self.pop_number()
        if not 0 <= addr < len(self.memory):
            raise ForthError(f"no variable at {addr}")
        return addr

    def push(self, value) -> None:
        if len(self.stack) >= MAX_STACK:
            raise ForthError("stack overflow")
        self.stack.append(value)

    # ------------------------------------------------------------------ #
    # Top-level interpreter (handles : ; VARIABLE CONSTANT, then executes)
    # ------------------------------------------------------------------ #

    def _interpret(self, tokens: Iterator[Token]) -> None:
        for kind, text in tokens:
            if kind == "STR":
                self._output.append(text)
                continue
            if kind == "STRLIT":
                self.push(text)
                continue
            word = upper(text)
            if word == ":":
                self._define_word(tokens)
            elif word == "VARIABLE":
                self._define_variable(tokens)
            elif word == "CONSTANT":
                self._define_constant(tokens)
            elif word in CONTROL_WORDS:
                raise ForthError(f"{word} can only be used inside a : definition")
            else:
                self._exec_ops([self._resolve(word)])

    def _next_word(self, tokens: Iterator[Token], context: str) -> str:
        try:
            kind, text = next(tokens)
        except StopIteration:
            raise ForthError(f"unexpected end of input after {context}") from None
        if kind != "WORD":
            raise ForthError(f"expected a name after {context}, got a string literal")
        return upper(text)

    def _define_word(self, tokens: Iterator[Token]) -> None:
        name = self._next_word(tokens, ":")
        self._nesting = 0
        body = self._compile_body(tokens, stop_words=(";",))
        if body.stop != ";":
            raise ForthError(f"unterminated : {name} definition (missing ;)")
        self.dictionary[name] = ("WORD", body.ops)

    def _define_variable(self, tokens: Iterator[Token]) -> None:
        name = self._next_word(tokens, "VARIABLE")
        addr = len(self.memory)
        self.memory.append(0)
        self.dictionary[name] = ("BUILTIN", lambda vm, a=addr: vm.push(a))

    def _define_constant(self, tokens: Iterator[Token]) -> None:
        name = self._next_word(tokens, "CONSTANT")
        value = self.pop()
        self.dictionary[name] = ("BUILTIN", lambda vm, v=value: vm.push(v))

    # ------------------------------------------------------------------ #
    # Compiler: token stream -> nested op list, for the body of a : ; word
    # or a control-flow branch/loop body.
    # ------------------------------------------------------------------ #

    class _Body:
        def __init__(self, ops: List[Op], stop: str) -> None:
            self.ops = ops
            self.stop = stop  # which stop-word ended this body

    def _compile_body(self, tokens: Iterator[Token], stop_words: Tuple[str, ...]) -> "_Body":
        ops: List[Op] = []
        for kind, text in tokens:
            if kind == "STR":
                ops.append(("PRINT_STR", text))
                continue
            if kind == "STRLIT":
                ops.append(("LIT", text))
                continue
            word = upper(text)
            if word in stop_words:
                return ForthVM._Body(ops, word)
            if word in ("IF", "BEGIN", "DO"):
                self._nesting += 1
                if self._nesting > MAX_NESTING:
                    raise ForthError("nested too deeply")
            if word == "IF":
                ops.append(self._compile_if(tokens))
                self._nesting -= 1
            elif word == "BEGIN":
                ops.append(self._compile_begin(tokens))
                self._nesting -= 1
            elif word == "DO":
                body = self._compile_body(tokens, stop_words=("LOOP",))
                ops.append(("DO", body.ops))
                self._nesting -= 1
            elif word in (";", "ELSE", "THEN", "UNTIL", "WHILE", "REPEAT", "AGAIN", "LOOP"):
                raise ForthError(f"{word} without matching opener")
            elif word == ":":
                raise ForthError(": cannot be nested inside another definition")
            elif word in ("VARIABLE", "CONSTANT"):
                raise ForthError(f"{word} cannot be used inside a : definition")
            else:
                number = _parse_number(word)
                if number is not None:
                    ops.append(("LIT", number))
                else:
                    ops.append(("CALL", word))
        raise ForthError(f"unexpected end of input, expected one of {stop_words}")

    def _compile_if(self, tokens: Iterator[Token]) -> Op:
        true_body = self._compile_body(tokens, stop_words=("ELSE", "THEN"))
        if true_body.stop == "ELSE":
            false_body = self._compile_body(tokens, stop_words=("THEN",))
            return ("IF", true_body.ops, false_body.ops)
        return ("IF", true_body.ops, [])

    def _compile_begin(self, tokens: Iterator[Token]) -> Op:
        first = self._compile_body(tokens, stop_words=("UNTIL", "WHILE", "AGAIN"))
        if first.stop == "UNTIL":
            return ("BEGIN_UNTIL", first.ops)
        if first.stop == "AGAIN":
            return ("BEGIN_AGAIN", first.ops)
        loop_body = self._compile_body(tokens, stop_words=("REPEAT",))
        return ("BEGIN_WHILE", first.ops, loop_body.ops)

    # ------------------------------------------------------------------ #
    # Execution
    # ------------------------------------------------------------------ #

    def _resolve(self, word: str) -> Op:
        number = _parse_number(word)
        if number is not None:
            return ("LIT", number)
        return ("CALL", word)

    def _exec_ops(self, ops: List[Op]) -> None:
        for op in ops:
            self._exec_one(op)

    def _exec_one(self, op: Op) -> None:
        if self.step_limit is not None:
            self._steps += 1
            if self._steps > self.step_limit:
                raise StepLimitExceeded(f"exceeded step_limit={self.step_limit} ops")
        kind = op[0]
        if kind == "LIT":
            self.push(op[1])
        elif kind == "PRINT_STR":
            self._output.append(op[1])
        elif kind == "CALL":
            self._call(op[1])
        elif kind == "IF":
            _, true_ops, false_ops = op
            flag = self.pop()
            self._exec_ops(true_ops if flag != FALSE else false_ops)
        elif kind == "BEGIN_UNTIL":
            _, body = op
            while True:
                self._exec_ops(body)
                if self.pop() != FALSE:
                    break
        elif kind == "BEGIN_WHILE":
            _, cond_ops, loop_ops = op
            while True:
                self._exec_ops(cond_ops)
                if self.pop() == FALSE:
                    break
                self._exec_ops(loop_ops)
        elif kind == "BEGIN_AGAIN":
            # Unconditional — no flag popped, unlike UNTIL/WHILE. Only ever
            # terminates via an exception (step_limit, or a builtin raising
            # one) — there's no EXIT/QUIT word in this prototype to break out
            # from Forth code itself, same as real hardware relying on reset.
            _, body = op
            while True:
                self._exec_ops(body)
        elif kind == "DO":
            _, body = op
            start = self.pop_number()
            limit = self.pop_number()
            if start < limit and len(self.loop_stack) >= MAX_LOOPS:
                raise ForthError("too many loops inside each other")
            index = start
            while index < limit:
                self.loop_stack.append(index)
                try:
                    self._exec_ops(body)
                finally:
                    self.loop_stack.pop()
                index += 1
        else:
            raise ForthError(f"internal error: unknown op {op!r}")

    def _call(self, word: str) -> None:
        entry = self.dictionary.get(word)
        if entry is None:
            raise ForthError(f"? {word}")
        tag, payload = entry
        if tag == "BUILTIN":
            payload(self)
        else:
            if self._calls == MAX_CALLS:
                raise ForthError("too many calls inside each other")
            self._calls += 1
            self._exec_ops(payload)
            self._calls -= 1

    # ------------------------------------------------------------------ #
    # Builtins
    # ------------------------------------------------------------------ #

    def _register_builtins(self) -> None:
        def word(name):
            def deco(fn):
                self.dictionary[name] = ("BUILTIN", fn)
                return fn

            return deco

        def binop(name, fn):
            def impl(vm):
                b = vm.pop_number()
                a = vm.pop_number()
                try:
                    vm.push(wrap(fn(a, b)))
                except ZeroDivisionError:
                    raise ForthError("division by zero") from None

            self.dictionary[name] = ("BUILTIN", impl)

        def cmp(name, fn, of_strings=False):
            def impl(vm):
                b = vm.pop() if of_strings else vm.pop_number()
                a = vm.pop() if of_strings else vm.pop_number()
                vm.push(TRUE if fn(a, b) else FALSE)

            self.dictionary[name] = ("BUILTIN", impl)

        # Arithmetic — // and % are floor-based, matching Forth convention
        binop("+", lambda a, b: a + b)
        binop("-", lambda a, b: a - b)
        binop("*", lambda a, b: a * b)
        binop("/", lambda a, b: a // b)
        binop("MOD", lambda a, b: a % b)

        # Comparison — ANS Forth booleans: TRUE=-1, FALSE=0
        cmp("=", lambda a, b: a == b, of_strings=True)
        cmp("<>", lambda a, b: a != b, of_strings=True)
        cmp("<", lambda a, b: a < b)
        cmp(">", lambda a, b: a > b)
        cmp("<=", lambda a, b: a <= b)
        cmp(">=", lambda a, b: a >= b)

        # Bitwise/logical — Forth booleans are just integers, so these do double duty
        binop("AND", lambda a, b: a & b)
        binop("OR", lambda a, b: a | b)
        binop("XOR", lambda a, b: a ^ b)

        @word("INVERT")
        def _invert(vm):
            vm.push(~vm.pop_number())

        @word("NEGATE")
        def _negate(vm):
            vm.push(wrap(-vm.pop_number()))

        # Stack manipulation
        @word("DUP")
        def _dup(vm):
            a = vm.pop()
            vm.push(a)
            vm.push(a)

        @word("DROP")
        def _drop(vm):
            vm.pop()

        @word("SWAP")
        def _swap(vm):
            b = vm.pop()
            a = vm.pop()
            vm.push(b)
            vm.push(a)

        @word("OVER")
        def _over(vm):
            b = vm.pop()
            a = vm.pop()
            vm.push(a)
            vm.push(b)
            vm.push(a)

        @word("ROT")
        def _rot(vm):
            c = vm.pop()
            b = vm.pop()
            a = vm.pop()
            vm.push(b)
            vm.push(c)
            vm.push(a)

        # Memory
        @word("@")
        def _fetch(vm):
            vm.push(vm.memory[vm.cell()])

        @word("!")
        def _store(vm):
            addr = vm.cell()
            vm.memory[addr] = vm.pop()

        @word("ALLOT")
        def _allot(vm):
            count = vm.pop_number()
            if count < 0:
                raise ForthError("ALLOT of less than nothing")
            if len(vm.memory) + count > MAX_CELLS:
                raise ForthError("memory is full")
            vm.memory.extend([0] * count)

        # Loop index
        @word("I")
        def _loop_index(vm):
            if not vm.loop_stack:
                raise ForthError("I used outside a DO ... LOOP")
            vm.push(vm.loop_stack[-1])

        # Output
        @word(".")
        def _print(vm):
            vm._output.append(str(vm.pop()))

        @word("EMIT")
        def _emit(vm):
            vm._output.append(character(vm.pop_number()))

        @word("CR")
        def _cr(vm):
            vm._output.append("\n")
