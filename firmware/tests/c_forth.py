# SPDX-License-Identifier: GPL-3.0-only
"""firmware/src/forth with the interface of the prototype's GridnetVM."""

import ctypes
import sys

from test_against_simulator import HERE, CAddr, lib

sys.path.insert(0, str(HERE.parents[1] / "tools" / "forth-vm"))

from forth_vm.gridnet import BROADCAST_ADDR, SandboxViolation, Screen, SentMessage  # noqa: E402
from forth_vm.vm import ForthError, StepLimitExceeded  # noqa: E402

DONE, BUSY, WAITING, KEY, MESSAGE, SENDING, FAILED = range(7)
UNKNOWN_WORD, NO_ROOM, MEMORY, STORAGE, MESSAGE_SIZE = 1, 11, 13, 14, 15
LINE = 32

pointer, u32, i32, flag, size = (ctypes.c_void_p, ctypes.c_uint32, ctypes.c_int32, ctypes.c_bool, ctypes.c_size_t)
READ = WRITE = ctypes.CFUNCTYPE(flag, pointer, u32, pointer)
SOURCE = ctypes.CFUNCTYPE(ctypes.c_int, pointer)
PRINT = ctypes.CFUNCTYPE(None, pointer, pointer, size)
SCREEN = ctypes.CFUNCTYPE(None, pointer, ctypes.c_uint, ctypes.c_uint, pointer, size)
CLEAR = ctypes.CFUNCTYPE(None, pointer)
GET_KEY = ctypes.CFUNCTYPE(i32, pointer, flag)
RECEIVE = ctypes.CFUNCTYPE(flag, pointer, ctypes.POINTER(CAddr), pointer, ctypes.POINTER(size))
SEND = ctypes.CFUNCTYPE(flag, pointer, CAddr, pointer, size)


SIZE = COUNT = ctypes.CFUNCTYPE(i32, pointer, ctypes.c_char_p)
FILE_READ = FILE_WRITE = ctypes.CFUNCTYPE(flag, pointer, ctypes.c_char_p, u32, pointer, size)
REMOVE = ctypes.CFUNCTYPE(flag, pointer, ctypes.c_char_p)


class CFiles(ctypes.Structure):
    _fields_ = [("ctx", pointer), ("size", SIZE), ("read", FILE_READ), ("write", FILE_WRITE), ("remove", REMOVE),
                ("count", COUNT), ("list", pointer), ("rename", pointer), ("app", ctypes.c_char * 8),
                ("known", ctypes.c_char * 8), ("known_lines", i32), ("line", ctypes.c_uint8 * 256)]


class PowerCut(Exception):
    pass


class Disk:
    """The files of a small file system. `cut` is after how many changes power fails;
    from then on nothing works."""

    def __init__(self):
        self.files, self.cut = {}, None

    def change(self):
        if self.cut is not None:
            self.cut -= 1
        return self.cut is None or self.cut >= 0

    def dead(self):
        return self.cut is not None and self.cut < 0

    def attach(self, app):
        def path(raw):
            name = raw.decode()
            assert name.startswith(f"/lfs/apps/{app}/") and name.count("/") == 4 and ".." not in name, name
            return name

        def size_of(_, raw):
            return -2 if self.dead() else len(self.files[path(raw)]) if path(raw) in self.files else -1

        def read(_, raw, start, data, length):
            found = self.files.get(path(raw), b"")[start:start + length]
            if self.dead() or len(found) < length:
                return False
            ctypes.memmove(data, found, length)
            return True

        def write(_, raw, start, data, length):
            old = self.files.get(path(raw), b"")
            assert start <= len(old) and start + length <= 4096
            if not self.change():
                return False
            self.files[path(raw)] = old[:start] + ctypes.string_at(data, length) + old[start + length:]
            return True

        def remove(_, raw):
            if not self.change():
                return False
            del self.files[path(raw)]
            return True

        def count(_, raw):
            assert raw.decode() == f"/lfs/apps/{app}"
            return -2 if self.dead() else sum(name.startswith(raw.decode() + "/") for name in self.files)

        return CFiles(None, SIZE(size_of), FILE_READ(read), FILE_WRITE(write), REMOVE(remove), COUNT(count),
                      None, None, app.encode())  # the last two are not for files.c


class CHost(ctypes.Structure):
    _fields_ = [("ctx", pointer), ("read", READ), ("write", WRITE), ("source", SOURCE), ("print", PRINT),
                ("screen", SCREEN), ("clear", CLEAR), ("key", GET_KEY), ("send", SEND),
                ("receive", RECEIVE), ("files", pointer),
                ("lines", pointer), ("get_line", pointer), ("put_line", pointer), ("erase", pointer),
                ("may_broadcast", flag)]


class CPublic(ctypes.Structure):
    _fields_ = [("error", ctypes.c_int), ("line", u32), ("token", ctypes.c_char * 32), ("wait_until", ctypes.c_int64)]


for name, result, arguments in (
    ("peek_forth_size", size, []),
    ("peek_forth_depth", size, [pointer]),
    ("peek_forth_stack", ctypes.c_int, [pointer, size, ctypes.POINTER(i32), ctypes.c_char_p]),
    ("gn_forth_init", None, [pointer, ctypes.POINTER(CHost), u32]),
    ("gn_forth_run", ctypes.c_int, [pointer, ctypes.c_int64, ctypes.c_uint]),
    ("gn_app_name", flag, [ctypes.c_char_p, ctypes.c_char_p]),
    ("gn_app_wrap", size, [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p, size]),
    ("gn_app_unwrap", flag, [ctypes.c_char_p, ctypes.c_char_p, size]),
    ("gn_forth_stop", None, [pointer]),
    ("gn_forth_error_text", ctypes.c_char_p, [ctypes.c_int]),
):
    function = getattr(lib, name)
    function.restype, function.argtypes = result, arguments


def app_name(file):
    out = ctypes.create_string_buffer(8)
    return out.raw if lib.gn_app_name(out, file.encode()) else None


def wrap(name, text):
    out = ctypes.create_string_buffer(8 + len(text))
    assert lib.gn_app_wrap(out, name, text, len(text)) == 8 + len(text)
    return out.raw


def unwrap(payload):
    name = ctypes.create_string_buffer(8)
    return (name.raw, payload[8:]) if lib.gn_app_unwrap(name, payload, len(payload)) else None


class CForth:
    def __init__(self, address="00.00.00.00", allow_broadcast=False, output=None, step_limit=None, memory=128 * 1024,
                 steps=1000, refuse=lambda: False, app="APP", disk=None):
        self.address, self.step_limit = address, step_limit
        self.inbox = []
        self.screen, self.outbox, self._keyboard, self._output = Screen(), [], [], []
        self._ms, self._source, self._steps, self._refuse = 0, iter(b""), steps, refuse
        self._chip = ctypes.create_string_buffer(b"\xA5" * memory, memory)
        chip = ctypes.addressof(self._chip)

        def read(_, addr, data):
            ctypes.memmove(data, chip + addr, LINE)
            return True

        def write(_, addr, data):
            ctypes.memmove(chip + addr, data, LINE)
            return True

        def key(_, take):
            if not self._keyboard:
                return -1
            return self._keyboard.pop(0) if take else self._keyboard[0]

        def send(_, dst, data, length):
            if self._refuse():
                return False
            dst = BROADCAST_ADDR if bytes(dst.b) == b"\xFF" * 4 else ".".join(f"{b:02d}" for b in dst.b)
            self.outbox.append(SentMessage(self.address, dst, ctypes.string_at(data, length), self.now))
            return True

        def receive(_, src, text, length):
            if self.inbox and text:
                address, payload = self.inbox.pop(0)
                src[0].b[:] = list(map(int, address.split(".")))
                length[0] = len(payload)
                ctypes.memmove(text, payload, len(payload))
                return True
            return bool(self.inbox)

        self.app, self.disk = app, disk or Disk()
        self._files = self.disk.attach(app)
        store = [ctypes.cast(getattr(lib, f"gn_files_{name}"), pointer) for name in ("lines", "get", "put", "erase")]
        self._host = CHost(
            None, READ(read), WRITE(write), SOURCE(lambda _: next(self._source, -1)),
            PRINT(lambda _, text, length: self._output.append(ctypes.string_at(text, length))),
            SCREEN(lambda _, x, y, text, length: self.screen.write(x, y, ctypes.string_at(text, length).decode())),
            CLEAR(lambda _: self.screen.clear()), GET_KEY(key), SEND(send), RECEIVE(receive),
            ctypes.addressof(self._files), *store, allow_broadcast)
        self._memory = ctypes.create_string_buffer(lib.peek_forth_size())
        self._f = ctypes.addressof(self._memory)
        self.public = CPublic.from_buffer(self._memory)
        lib.gn_forth_init(self._f, ctypes.byref(self._host), memory)

    def feed_keys(self, keys):
        self._keyboard.extend(map(ord, keys))

    @property
    def files(self):
        found = {}
        for name in sorted(self.disk.files):
            file, part = name.rsplit("/", 1)[1].split(".")
            data = self.disk.files[name]
            lines = found.setdefault(file, [])
            assert len(lines) == 16 * int(part, 16) and len(data) % 256 == 0
            lines += [data[i + 1:i + 1 + data[i]].decode() for i in range(0, len(data), 256)]
        return found

    def feed_message(self, src, payload):
        self.inbox.append((src, payload))

    def run(self, text):
        # Not the same count as the prototype's: here reading a word is a step too.
        left = None if self.step_limit is None else 4 * self.step_limit
        self._source = iter(text.encode())
        while True:
            status = lib.gn_forth_run(self._f, self._ms, self._steps)
            if status == DONE:
                return
            if status == FAILED:
                error, token = self.public.error, self.public.token.decode(errors="replace")
                text = f"? {token}" if error == UNKNOWN_WORD else lib.gn_forth_error_text(error).decode()
                assert error != MEMORY
                raise (SandboxViolation if error >= MESSAGE_SIZE else ForthError)(text)
            if status == WAITING:
                self._ms = self.public.wait_until
            if status == KEY:
                lib.gn_forth_stop(self._f)
                raise ForthError("KEY: no input available")
            if status == MESSAGE:
                lib.gn_forth_stop(self._f)
                raise ForthError("GET-MSG: no message available")
            if left is not None:
                left -= self._steps if status == BUSY else 1
                if left <= 0:
                    lib.gn_forth_stop(self._f)
                    raise StepLimitExceeded

    @property
    def now(self):
        return self._ms / 1000

    @property
    def output(self):
        return b"".join(self._output).decode()

    def clear_output(self):
        self._output.clear()

    @property
    def stack(self):
        found = []
        for i in range(lib.peek_forth_depth(self._f)):
            value, text = i32(), ctypes.create_string_buffer(256)
            length = lib.peek_forth_stack(self._f, i, ctypes.byref(value), text)
            found.append(value.value if length < 0 else text.raw[:length].decode())
        return found
