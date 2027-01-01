# SPDX-License-Identifier: GPL-3.0-only
"""firmware/src/storage on a flash in memory. Its records go to the simulator's
Store as well, so that after every reboot the two can be compared."""

import ctypes

from test_against_simulator import CAddr, c_addr, lib

SECTORS = 28
u8, u32, flag, pointer = ctypes.c_uint8, ctypes.c_uint32, ctypes.c_bool, ctypes.c_void_p

for name, result, arguments in (
    ("peek_storage_size", ctypes.c_size_t, []),
    ("peek_storage_mount", flag, [pointer, pointer, u32]),
    ("peek_storage_state", None, [pointer, ctypes.POINTER(u32), ctypes.POINTER(flag)]),
    ("gn_storage_identity", flag, [pointer, ctypes.POINTER(CAddr), ctypes.c_char_p]),
    ("gn_storage_set_identity", flag, [pointer, CAddr, ctypes.c_char_p]),
    ("gn_storage_load_auth", None, [pointer, pointer]),
    ("gn_storage_resume", None, [pointer, pointer, ctypes.c_int64]),
    ("gn_storage_store_peer", None, [pointer, u8, pointer]),
    ("gn_storage_store_delivered", None, [pointer, u8, u32]),
    ("gn_storage_store_week", None, [pointer, u8]),
    ("gn_storage_store", flag, [pointer, pointer, pointer]),
    ("gn_storage_load", flag, [pointer, u32, pointer]),
    ("gn_storage_store_age", None, [pointer, u32, u32]),
    ("gn_storage_store_seq", flag, [pointer, u32]),
    ("gn_storage_store_introduced", None, [pointer]),
    ("gn_storage_settled", None, [pointer, u32]),
):
    function = getattr(lib, name)
    function.restype, function.argtypes = result, arguments


class CStorage:
    def __init__(self, own, secret, flash=None):
        self.flash = ctypes.create_string_buffer(flash or b"\xff" * (SECTORS * 4096), SECTORS * 4096)
        self._memory = ctypes.create_string_buffer(lib.peek_storage_size())
        self._s = ctypes.addressof(self._memory)
        assert lib.peek_storage_mount(self._s, ctypes.addressof(self.flash), SECTORS)
        address, seed = CAddr(), ctypes.create_string_buffer(32)
        if flash is None:
            assert lib.gn_storage_set_identity(self._s, c_addr(own), secret)
        assert lib.gn_storage_identity(self._s, ctypes.byref(address), seed)
        assert (bytes(address.b), seed.raw) == (own.to_bytes(), secret)

    @classmethod
    def switched_on(cls, own, store):
        """A device with what the last one left in `store`."""
        last = getattr(store, "storage", None)
        store.storage = cls(own, store.secret, last and last.flash.raw)
        return store.storage

    def __deepcopy__(self, memo):
        copy = object.__new__(CStorage)
        copy.flash = ctypes.create_string_buffer(self.flash.raw, len(self.flash))
        return copy  # only the flash survives

    def __getattr__(self, name):
        function = getattr(lib, "gn_storage_" + name)
        return lambda *args: function(self._s, *args)

    def state(self):
        seq, introduced = u32(), flag()
        lib.peek_storage_state(self._s, ctypes.byref(seq), ctypes.byref(introduced))
        return seq.value, introduced.value
