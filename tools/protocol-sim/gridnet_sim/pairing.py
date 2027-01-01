# SPDX-License-Identifier: GPL-3.0-only
"""How a Terminal and its Adapter get to know each other (docs/pairing.md).

The Adapter has no buttons and no screen. For some minutes after it gets power
it can be paired with; then its light flashes a code of four digits, and the
user types that into the Terminal. The code itself is never sent. It goes into
CPace (draft-irtf-cfrg-cpace, X25519 and SHA-512), which gives whoever does not
know it one guess for each code shown, and nothing to try guesses on afterwards.

Time is in milliseconds. The frames go over the mesh radio and are not
GRIDNET packets: an Adapter that belongs to nobody has no address yet.
"""

from __future__ import annotations

import hashlib
from dataclasses import dataclass
from enum import Enum
from typing import Callable, List, Optional

from .address import Address
from .sealing import TAG_SIZE, decrypt, encrypt, x25519

WINDOW = 5 * 60_000  # after getting power
CODE_LIFETIME = 2 * 60_000
TRIES = 5  # per window
REPEAT = 1000
REPEATS = 10
CODE_LENGTH = 4  # digits from 1 to 6
FLASH, BETWEEN_DIGITS, BETWEEN_ROUNDS = 300, 1500, 4000
MAX_LINKS = 4  # Adapters a Terminal remembers

MAGIC = b"GNP1"
SEEK, HERE, ASK, SHOWING, TRY, ANSWER, CLAIM, GRANT = range(1, 9)
ID, NONCE, POINT, WIFI = 8, 16, 32, 16
LENGTH = {SEEK: 0, HERE: ID + 1, ASK: ID + NONCE, SHOWING: 2 * NONCE, TRY: NONCE + POINT,
          ANSWER: NONCE + POINT + TAG_SIZE, CLAIM: NONCE + 1 + 4 + 32 + TAG_SIZE, GRANT: NONCE + 4 + 32 + WIFI + TAG_SIZE}
VERSION = b"gridnet pairing v1"

_P = 2**255 - 19
_A = 486662


# ---------------------------------------------------------------------- #
# CPace
# ---------------------------------------------------------------------- #

def _lv(*parts: bytes) -> bytes:
    return b"".join(bytes([len(p)]) + p for p in parts)  # none is longer than 127


def _elligator2(r: int) -> int:
    """The u coordinate for a field element."""
    u = -_A * pow(1 + 2 * r * r, -1, _P) % _P
    is_square = pow(u * (u * u + _A * u + 1) % _P, (_P - 1) // 2, _P) != _P - 1
    return u if is_square else (-u - _A) % _P


def cpace_generator(password: bytes, channel: bytes, sid: bytes) -> bytes:
    dsi = b"CPace255"
    zeros = bytes(max(0, 128 - 1 - len(_lv(password)) - len(_lv(dsi))))
    digest = hashlib.sha512(_lv(dsi, password, zeros, channel, sid)).digest()[:32]
    return _elligator2(int.from_bytes(digest, "little") % 2**255 % _P).to_bytes(32, "little")


def cpace_key(sid: bytes, secret: bytes, theirs: bytes, ya: bytes, yb: bytes, ad_a=b"", ad_b=b"") -> Optional[bytes]:
    """None if `theirs` is one of the points that lead to the same key whatever
    the secret."""
    shared = x25519(secret, theirs)
    if shared == bytes(32):
        return None
    return hashlib.sha512(_lv(b"CPace255_ISK", sid, shared) + _lv(ya, ad_a, yb, ad_b)).digest()


# ---------------------------------------------------------------------- #
# What both sides share
# ---------------------------------------------------------------------- #

@dataclass
class Link:
    """What a Terminal keeps about an Adapter, and an Adapter about itself."""
    address: Address
    key: bytes
    wifi: bytes

    @property
    def network(self) -> str:
        return "GRIDNET-" + hashlib.sha512(self.key).hexdigest()[:8].upper()

    @property
    def passphrase(self) -> str:
        return self.wifi.hex()


def add_link(links: List[Link], new: Link) -> List[Link]:
    """Newest last. An Adapter that is known already is replaced, or else the
    oldest if there are too many."""
    return ([link for link in links if link.key != new.key] + [new])[-MAX_LINKS:]


def adapter_address(terminal: Address, number: int = 0) -> Address:
    """`number`: 0-3, because a Terminal can have several."""
    raw = terminal.to_bytes()
    return Address.from_bytes(raw[:3] + bytes([(raw[3] + 32 * number) % 128 + 128]))


def free_number(terminal: Address, links: List[Link]) -> int:
    """For the next Adapter: one whose address none of the others has. If there
    is none, that of the oldest, which has to go."""
    taken = [link.address for link in links]
    for number in range(4):
        if adapter_address(terminal, number) not in taken:
            return number
    return next(number for number in range(4) if adapter_address(terminal, number) == taken[0])


def _frame(kind: int, *parts: bytes) -> bytes:
    return MAGIC + bytes([kind]) + b"".join(parts)


def _seal(key: bytes, number: int, head: bytes, plain: bytes) -> bytes:
    """`head` is everything before the sealed part, and covered."""
    return head + encrypt(key, bytes([number]) + bytes(11), plain, head)


def _open(key: bytes, number: int, frame: bytes, head: int) -> Optional[bytes]:
    return decrypt(key, bytes([number]) + bytes(11), frame[head:], frame[:head])


def _parse(frame: bytes):
    kind = frame[4] if len(frame) > 4 and frame[:4] == MAGIC else 0
    return (kind, frame[5:]) if kind in LENGTH and len(frame) == 5 + LENGTH[kind] else (0, b"")


class _Exchange:
    """One side of CPace, and the two keys that come out of it."""

    def __init__(self, adapter_id: bytes, na: bytes, nb: bytes, code: bytes, secret: bytes):
        self.sid, self.secret = na + nb, secret
        self.public = x25519(secret, cpace_generator(code, VERSION + adapter_id, self.sid))

    def keys(self, theirs: bytes, we_are_terminal: bool):
        ya, yb = (self.public, theirs) if we_are_terminal else (theirs, self.public)
        shared = cpace_key(self.sid, self.secret, theirs, ya, yb)
        if shared is None:
            return None
        both = hashlib.sha512(VERSION + shared).digest()
        return both[:32], both[32:]  # the Terminal seals with the first, the Adapter with the second


# ---------------------------------------------------------------------- #
# The Adapter
# ---------------------------------------------------------------------- #

class Light(Enum):
    FREE = 0  # nothing to show, whatever else it is used for
    OFF = 1
    ON = 2


class Adapter:
    """`own` is the address and Wi-Fi key from an earlier pairing, or None.
    `keep(own, terminal, its key)` has to store them and say whether it could."""

    def __init__(self, key: bytes, own: Optional[Link], send: Callable[[bytes], None],
                 random_bytes: Callable[[int], bytes], keep: Callable[[Link, Address, bytes], bool], now: int):
        self.key, self.own, self._send, self._random, self._keep = key, own, send, random_bytes, keep
        self.id = random_bytes(ID)
        self.tries, self._closes_at = TRIES, now + WINDOW
        self._end()

    def _end(self) -> None:
        self._state = None  # or the kind of frame that we wait for
        self._na = self._nb = self._code = self._last_try = self._reply = b""
        self._keys = None
        self._shown_at = 0

    def _is_open(self, now: int) -> bool:
        return now < self._closes_at and self.tries > 0

    def _expire(self, now: int) -> None:
        if self._state is not None and now - self._shown_at >= CODE_LIFETIME:
            self._end()

    def light(self, now: int) -> Light:
        self._expire(now)
        if self._state != TRY:
            return Light.FREE
        at = now - self._shown_at
        at %= sum(2 * FLASH * digit + BETWEEN_DIGITS for digit in self._code) + BETWEEN_ROUNDS
        for digit in self._code:
            if at < 2 * FLASH * digit:
                return Light.OFF if at // FLASH % 2 else Light.ON
            at -= 2 * FLASH * digit + BETWEEN_DIGITS
            if at < 0:
                break
        return Light.OFF

    def receive(self, frame: bytes, now: int) -> None:
        kind, body = _parse(frame)
        self._expire(now)
        if kind == SEEK and self._is_open(now):
            self._send(_frame(HERE, self.id, bytes([self.own is not None])))
        elif kind == ASK and body[:ID] == self.id:
            self._on_ask(body[ID:], now)
        elif self._state is None or body[:NONCE] != self._nb:
            pass
        elif kind == TRY:
            self._on_try(body[NONCE:])
        elif kind == CLAIM:
            self._on_claim(frame)

    def _on_ask(self, na: bytes, now: int) -> None:
        if self._state is None or na != self._na:
            if not self._is_open(now):
                return
            self._end()
            code = b""
            while len(code) < CODE_LENGTH:
                byte = self._random(1)[0]
                if byte < 252:
                    code += bytes([1 + byte % 6])
            self._code, self._na, self._nb = code, na, self._random(NONCE)
            self._state, self._shown_at = TRY, now
        if self._state == TRY:
            self._send(_frame(SHOWING, self._na, self._nb))

    def _on_try(self, theirs: bytes) -> None:
        if self._state == TRY:
            # One guess for each code, right or wrong: we do not learn which
            # until the Terminal answers, and it need not.
            self.tries -= 1
            exchange = _Exchange(self.id, self._na, self._nb, self._code, self._random(32))
            self._keys = exchange.keys(theirs, False)
            if self._keys is None:
                self._end()
                return
            self._state, self._last_try = CLAIM, theirs
            self._reply = _seal(self._keys[1], 0, _frame(ANSWER, self._nb, exchange.public), b"")
        elif self._state != CLAIM or theirs != self._last_try:
            return
        self._send(self._reply)

    def _on_claim(self, frame: bytes) -> None:
        if self._state == CLAIM:
            claim = _open(self._keys[0], 0, frame, 5 + NONCE)
            if claim is None:
                return
            terminal, own = Address.from_bytes(claim[1:5]), self.own
            if own is None or claim[0] & 1:
                # Whoever knew the old Wi-Fi key is out.
                own = Link(adapter_address(terminal, claim[0] >> 1 & 3), self.key, self._random(WIFI))
            if not self._keep(own, terminal, claim[5:]):
                return  # it will ask again
            self.own, self.tries = own, self.tries + 1
            self._state = GRANT
            self._reply = _seal(self._keys[1], 1, _frame(GRANT, self._nb), own.address.to_bytes() + self.key + own.wifi)
        if self._state == GRANT:
            self._send(self._reply)


# ---------------------------------------------------------------------- #
# The Terminal
# ---------------------------------------------------------------------- #

class Result(Enum):
    CODE_WANTED = 0  # the light is flashing; call enter()
    PAIRED = 1  # with `link`
    WRONG_CODE = 2  # choose() again for a new one
    NO_ANSWER = 3


class Terminal:
    """`found(id, owned)` is called whenever an Adapter answers to seek(). The
    strongest signal is most likely the right one, and if the light does not
    flash after choose(), it was not."""

    def __init__(self, address: Address, key: bytes, send: Callable[[bytes], None],
                 random_bytes: Callable[[int], bytes], found: Callable[[bytes, bool], None],
                 result: Callable[[Result, Optional[Link]], None]):
        self.address, self.key, self._send, self._random = address, key, send, random_bytes
        self._found, self._result = found, result
        self.stop()

    def stop(self) -> None:
        self._state = None  # or the kind of frame that we wait for
        self._id = self._na = self._nb = self._frame = b""
        self._keys = self._exchange = self._send_at = None
        self._take_over, self._number, self._left = False, 0, 0

    def _say(self, wait_for: int, frame: bytes, now: int) -> None:
        self._state, self._frame, self._send_at, self._left = wait_for, frame, now, REPEATS
        self.run(now)

    def seek(self, now: int) -> None:
        self.stop()
        self._say(HERE, _frame(SEEK), now)

    def choose(self, adapter_id: bytes, take_over: bool, now: int, number: int = 0) -> None:
        """`take_over`: whoever was paired with it before no longer is.
        `number`: see free_number()."""
        self.stop()
        self._number = number
        self._id, self._take_over, self._na = adapter_id, take_over, self._random(NONCE)
        self._say(SHOWING, _frame(ASK, self._id, self._na), now)

    def enter(self, code: str, now: int) -> bool:
        """False if that cannot be a code, or none is wanted."""
        if self._state != TRY or len(code) != CODE_LENGTH or not set(code) <= set("123456"):
            return False
        self._exchange = _Exchange(self._id, self._na, self._nb, bytes(map(int, code)), self._random(32))
        self._say(ANSWER, _frame(TRY, self._nb, self._exchange.public), now)
        return True

    def run(self, now: int) -> None:
        if self._send_at is None or now < self._send_at:
            return
        if self._left == 0:
            self.stop()
            self._result(Result.NO_ANSWER, None)
            return
        if self._state != HERE:  # looking around has no end
            self._left -= 1
        self._send_at = now + REPEAT
        self._send(self._frame)

    def next(self) -> Optional[int]:
        return self._send_at

    def receive(self, frame: bytes, now: int) -> None:
        kind, body = _parse(frame)
        if kind == 0 or kind != self._state:
            return
        if kind == HERE:
            self._found(body[:ID], body[ID] != 0)
        elif kind == SHOWING and body[:NONCE] == self._na:
            self._state, self._nb, self._send_at = TRY, body[NONCE:], None
            self._result(Result.CODE_WANTED, None)
        elif kind == ANSWER and body[:NONCE] == self._nb:
            self._keys = self._exchange.keys(body[NONCE:NONCE + POINT], True)
            if self._keys is None or _open(self._keys[1], 0, frame, 5 + NONCE + POINT) is None:
                # Never wait for a better one: each is a guess at the code by
                # whoever sent it.
                self.stop()
                self._result(Result.WRONG_CODE, None)
                return
            claim = bytes([self._take_over | self._number << 1]) + self.address.to_bytes() + self.key
            self._say(GRANT, _seal(self._keys[0], 0, _frame(CLAIM, self._nb), claim), now)
        elif kind == GRANT and body[:NONCE] == self._nb:
            grant = _open(self._keys[1], 1, frame, 5 + NONCE)
            if grant is not None:
                self.stop()
                self._result(Result.PAIRED, Link(Address.from_bytes(grant[:4]), grant[4:36], grant[36:]))
