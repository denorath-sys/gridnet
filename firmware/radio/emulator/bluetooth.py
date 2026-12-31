# SPDX-License-Identifier: GPL-3.0-only
"""The real program of the Terminal's ESP32-C3, with the real NimBLE, and Bluetooth keyboards.

QEMU has no radio, so NimBLE's controller and everybody behind it are played by Bumble
(https://github.com/google/bumble), which has a Bluetooth LE of its own: with real pairing and
encryption keys, but no radio waves, no timing, and no Wi-Fi next to it.

    bluetooth.py <qemu-system-riscv32> <terminal_bluetooth.bin> <directory> <part>
"""
import asyncio
import logging
import os
import shutil
import sys
import time

from bumble import gatt, hci, ll
from bumble.controller import Controller
from bumble.core import AdvertisingData
from bumble.device import Device
from bumble.host import Host
from bumble.link import LocalLink
from bumble.pairing import PairingConfig, PairingDelegate
from bumble.transport.common import PacketParser

HELLO, SET_ADDRESS, STATUS = 0x01, 0x0C, 0x02
SEEK, CHOOSE, STOP, FORGET, STATE = range(0x18, 0x1D)
NEWS, KEY, ANSWER, WHO = 0x40, 0x42, 0x80, 2
NONE, AWAY, HERE, SEEKING, ASKING, CODE, REFUSED, UNSUITABLE, UNSTORED = range(9)

SIMPLE_MAP = bytes.fromhex(
    "05010906a101050719e029e71500250175019508810295017508810195057501050819012905910295017503"
    "9101950675081500256505071900296581" "00c0")
# A mouse with number 1, the keyboard with 2, and the sound keys with 3.
COMBINED_MAP = (
    bytes.fromhex("05010902a1018501050919012903150025017501950881020501093009317508950281" "06c0")
    + b"\x05\x01\x09\x06\xa1\x01\x85\x02" + SIMPLE_MAP[6:]
    + bytes.fromhex("050c0901a1018503190" "02a3c021500263c0295017510810" "0c0"))
MOUSE_MAP = bytes.fromhex("05010902a101050919012903150025017501950881020501093009317508950281" "06c0")

START = time.monotonic()


def say(text):
    print(f"{time.monotonic() - START:6.1f} s  {text}", flush=True)


class Radio(Controller):
    """Bluetooth 4.2, as NimBLE is set. With 5 it would be told of others in a way it has not asked for."""

    le_features = Controller.le_features & ~hci.LeFeatureMask.LE_EXTENDED_ADVERTISING
    dumb = False

    def on_hci_reset_command(self, command):
        for connection in list(self.le_connections.values()):
            connection.send_ll_control_pdu(ll.TerminateInd(hci.HCI_CONNECTION_TIMEOUT_ERROR))
        self.le_connections.clear()
        self.pending_le_connection = None
        self.le_scan_enable = 0
        return super().on_hci_reset_command(command)

    # Bumble's own does nothing for these three, and NimBLE waits for an answer.

    def on_hci_le_set_data_length_command(self, command):
        return hci.HCI_StatusAndConnectionHandleReturnParameters(hci.HCI_ErrorCode.SUCCESS, command.connection_handle)

    def on_hci_read_remote_version_information_command(self, command):
        if self.dumb:
            return
        self._send_hci_command_status(hci.HCI_COMMAND_STATUS_PENDING, command.op_code)
        self.send_hci_packet(hci.HCI_Read_Remote_Version_Information_Complete_Event(
            status=0, connection_handle=command.connection_handle, version=8, manufacturer_name=0xFFFF, subversion=0))

    def on_hci_le_create_connection_cancel_command(self, command):
        call, self.pending_le_connection = self.pending_le_connection, None
        if not call:
            return hci.HCI_StatusReturnParameters(hci.HCI_ErrorCode.COMMAND_DISALLOWED_ERROR)
        asyncio.get_running_loop().call_soon(self.send_hci_packet, hci.HCI_LE_Connection_Complete_Event(
            status=hci.HCI_ErrorCode.UNKNOWN_CONNECTION_IDENTIFIER_ERROR, connection_handle=0,
            role=hci.Role.CENTRAL, peer_address_type=call.peer_address_type, peer_address=call.peer_address,
            connection_interval=0, peripheral_latency=0, supervision_timeout=0, central_clock_accuracy=0))
        return hci.HCI_StatusReturnParameters(hci.HCI_ErrorCode.SUCCESS)


# ------------------------------- the main processor ------------------------------- #


def crc16(data):
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = (crc << 1 ^ 0x1021 if crc & 0x8000 else crc << 1) & 0xFFFF
    return crc


def encode(frame):
    data = frame + crc16(frame).to_bytes(2, "big")
    return b"\0" + b"".join(bytes([len(part) + 1]) + part for part in data.split(b"\0")) + b"\0"


def decode(data):
    out, at = b"", 0
    while at < len(data):
        out += data[at + 1:at + data[at]]
        at += data[at]
        out += b"\0" if at < len(data) else b""
    if at != len(data) or len(out) < 4 or crc16(out[:-2]) != int.from_bytes(out[-2:], "big"):
        return None  # what the boot ROM says
    return out[:-2]


class Terminal:
    """QEMU with the ESP32-C3, and the side of the GD32VF103."""

    def __init__(self, qemu, image, directory, link):
        self.qemu, self.directory, self.link = qemu, directory, link
        self.flash = f"{directory}/bluetooth.bin"
        shutil.copy(image, self.flash)
        self.typed, self.number, self.answers = "", 0, {}
        self.controller = None
        self.resets = 0

    async def start(self):
        plugs = {name: asyncio.get_running_loop().create_future() for name in ("console", "hci")}
        servers = []
        for name, plug in plugs.items():
            path = f"{self.directory}/{name}"
            if os.path.exists(path):
                os.unlink(path)
            servers.append(await asyncio.start_unix_server(
                lambda r, w, plug=plug: plug.set_result((r, w)), path))
        self.process = await asyncio.create_subprocess_exec(
            self.qemu, "-M", "esp32c3", "-nographic", "-monitor", "none", "-nic", "none",
            "-drive", f"file={self.flash},if=mtd,format=raw",
            "-serial", f"unix:{self.directory}/console", "-serial", f"unix:{self.directory}/hci",
            stdin=asyncio.subprocess.DEVNULL, stdout=asyncio.subprocess.DEVNULL)
        reader, self.writer = await plugs["console"]
        hci_reader, self.hci_writer = await plugs["hci"]
        for server in servers:
            server.close()
        self.controller = Radio("terminal", host_sink=self, link=self.link,
                                public_address="F0:F1:F2:F3:F4:F5")
        self.controller.random_address = self.controller.public_address  # what Bumble's link goes by
        self.tasks = [asyncio.create_task(self.listen(reader)), asyncio.create_task(self.nudge()),
                      asyncio.create_task(self.listen_hci(hci_reader))]
        await self.greet()

    async def stop(self):
        self.process.kill()
        await self.process.wait()
        for task in self.tasks:
            task.cancel()
        self.link.remove_controller(self.controller)
        for connection in list(self.controller.le_connections.values()):
            for other in self.link.controllers:  # its radio is silent now
                for theirs in list(other.le_connections.values()):
                    if theirs.peer_address == connection.self_address:
                        other.on_le_disconnected(theirs, hci.HCI_CONNECTION_TIMEOUT_ERROR)

    def on_packet(self, packet):
        self.hci_writer.write(packet)

    async def nudge(self):
        """Now and then QEMU does not tell of the last bytes until more come. This event means nothing."""
        while True:
            await asyncio.sleep(0.2)
            if self.controller.le_connections:
                self.on_packet(bytes(
                    hci.HCI_Command_Status_Event(status=0, num_hci_command_packets=1, command_opcode=0)))

    async def listen_hci(self, reader):
        parser = PacketParser(self.controller)
        while data := await reader.read(4096):
            parser.feed_data(data)

    async def listen(self, reader):
        line = b""
        while data := await reader.read(4096):
            for byte in data:
                if byte:
                    line += bytes([byte])
                    continue
                if line and not decode(line):
                    logging.getLogger("console").debug("%r", line)
                frame, line = decode(line) if line else None, b""
                if not frame:
                    continue
                if frame[0] == KEY:
                    self.typed += chr(frame[2] << 8 | frame[3])
                elif frame[0] == NEWS and frame[2] & 1:
                    self.resets += 1
                elif frame[0] & ANSWER:
                    self.answers[frame[0] & 0x7F, frame[1]] = frame[2:]

    async def ask(self, kind, data=b""):
        self.number = self.number % 255 + 1
        for _ in range(40):
            self.writer.write(encode(bytes([kind, self.number]) + data))
            for _ in range(50):
                await asyncio.sleep(0.01)
                if (answer := self.answers.pop((kind, self.number), None)) is not None:
                    if answer[0] == WHO:  # it has restarted
                        await self.greet()
                        return await self.ask(kind, data)
                    return answer[0], answer[1:]
        raise AssertionError("the ESP32-C3 does not answer")

    async def greet(self):
        self.answers.clear()
        assert await self.ask(HELLO, b"\x01") == (0, b"\x01")

    async def do(self, kind, data=b""):
        status, answer = await self.ask(kind, data)
        assert status == 0, (kind, status)
        return answer

    async def state(self):
        v = await self.do(STATE)
        found = [(v[i:i + 8], v[i + 9] - 256) for i in range(5, len(v), 10)]
        return v[0], int.from_bytes(v[1:5], "big"), found

    async def until(self, step, seconds=20.0):
        end = time.monotonic() + seconds
        while (state := await self.state())[0] != step:
            assert time.monotonic() < end, f"it is in {state} and not in {step}"
            await asyncio.sleep(0.05)
        return state

    async def seek(self, *keyboards):
        """Until it has found all of these, and nobody else."""
        await self.do(SEEK)
        want = {bytes([k.address.address_type]) + bytes(k.address) + b"\0" for k in keyboards}
        end = time.monotonic() + 20
        while {found[0] for found in (await self.state())[2]} != want:
            assert time.monotonic() < end, (await self.state(), want)
            await asyncio.sleep(0.1)

    async def choose(self, keyboard):
        a = keyboard.address
        await self.do(CHOOSE, bytes([a.address_type]) + bytes(a) + b"\0")

    async def types(self, keyboard, text):
        self.typed = ""
        await keyboard.type(text)
        await asyncio.sleep(0.3)
        assert self.typed == text, f"{self.typed!r} and not {text!r}"


# ---------------------------------- the keyboards --------------------------------- #


class Fingers(PairingDelegate):
    """Whoever holds the keyboard. `reads` gives the digits that they type."""

    def __init__(self, capability, reads):
        super().__init__(capability)
        self.reads = reads

    async def get_number(self):
        return await self.reads()


class Keyboard:
    """`old`: it cannot do Secure Connections. `mute`: it has no digits to type."""

    def __init__(self, link, address, terminal, report_map=SIMPLE_MAP, old=False, mute=False, wrong=False,
                 appearance=0x03C1):
        kind = hci.Address.PUBLIC_DEVICE_ADDRESS if address.startswith("00") else hci.Address.RANDOM_DEVICE_ADDRESS
        self.address = hci.Address(address, kind)
        self.terminal, self.report_map, self.wrong = terminal, report_map, wrong
        self.number = 2 if report_map == COMBINED_MAP else 0
        self.controller = Radio(address, link=link, public_address=address)
        self.device = Device(name="Keyboard", address=self.address, host=None)
        host = Host()
        host.controller = self.controller
        self.device.host = host
        fingers = Fingers(PairingDelegate.NO_OUTPUT_NO_INPUT if mute else PairingDelegate.KEYBOARD_INPUT_ONLY,
                          self.read_digits)
        self.device.pairing_config_factory = lambda connection: PairingConfig(
            sc=not old, mitm=not mute, bonding=True, delegate=fingers,
            identity_address_type=PairingConfig.AddressType(kind))
        protected = gatt.Characteristic.READABLE | gatt.Characteristic.READ_REQUIRES_ENCRYPTION
        self.reports = []

        def report(number, size):
            c = gatt.Characteristic(
                gatt.GATT_REPORT_CHARACTERISTIC,
                gatt.Characteristic.Properties.READ | gatt.Characteristic.Properties.NOTIFY, protected, bytes(size),
                [gatt.Descriptor(gatt.GATT_REPORT_REFERENCE_DESCRIPTOR, protected, bytes([number, 1]))])
            self.reports.append(c)
            return c

        lamps = gatt.Characteristic(
            gatt.GATT_REPORT_CHARACTERISTIC,
            gatt.Characteristic.Properties.READ | gatt.Characteristic.Properties.WRITE, protected, b"\0",
            [gatt.Descriptor(gatt.GATT_REPORT_REFERENCE_DESCRIPTOR, protected, bytes([self.number, 2]))])
        self.device.add_services([
            gatt.Service(gatt.GATT_HUMAN_INTERFACE_DEVICE_SERVICE, [
                gatt.Characteristic(gatt.GATT_PROTOCOL_MODE_CHARACTERISTIC, gatt.Characteristic.Properties.READ,
                                    gatt.Characteristic.READABLE, b"\1"),
                *([report(1, 3)] if self.number else []),
                report(self.number, 8),
                lamps,
                gatt.Characteristic(gatt.GATT_REPORT_MAP_CHARACTERISTIC, gatt.Characteristic.Properties.READ,
                                    protected, report_map),
            ]),
            gatt.Service(gatt.GATT_BATTERY_SERVICE, [
                gatt.Characteristic(gatt.GATT_BATTERY_LEVEL_CHARACTERISTIC, gatt.Characteristic.Properties.READ,
                                    gatt.Characteristic.READABLE, b"\x50")]),
        ])
        self.keys = self.reports[-1]
        self.appearance = appearance
        self.connection = None
        self.device.on("connection", self.on_connection)

    def on_connection(self, connection):
        self.connection = connection
        connection.on("disconnection", lambda reason: setattr(self, "connection", None))

    async def read_digits(self):
        _, code, _ = await self.terminal.until(CODE)
        await asyncio.sleep(0.5)
        return (code + 1) % 1000000 if self.wrong else code

    async def on(self):
        await self.device.power_on()
        self.controller.random_address = self.address  # what Bumble's link goes by

    async def advertise(self, pairing):
        flags = 4 | (2 if pairing else 0)
        self.device.advertising_data = bytes(AdvertisingData([
            (AdvertisingData.FLAGS, bytes([flags])),
            (AdvertisingData.APPEARANCE, self.appearance.to_bytes(2, "little")),
            (AdvertisingData.INCOMPLETE_LIST_OF_16_BIT_SERVICE_CLASS_UUIDS, b"\x12\x18"),
        ]))
        await self.device.start_advertising(auto_restart=False, own_address_type=self.address.address_type)

    async def silent(self):
        await self.device.stop_advertising()

    async def report(self, data):
        await self.device.notify_subscriber(self.connection, self.keys, data)

    async def type(self, text):  # without "i", which is elsewhere on a Turkish keyboard
        for c in text:
            await self.report(bytes([0, 0, 4 + ord(c) - ord("a"), 0, 0, 0, 0, 0]))
            await self.report(bytes(8))

    async def leave(self):
        if self.connection:
            await self.connection.disconnect()


# ------------------------------------- all ---------------------------------------- #


async def pair(t, keyboard):
    await keyboard.advertise(True)
    await t.seek(keyboard)
    await t.choose(keyboard)


async def begin(qemu, image, directory):
    link = LocalLink()
    t = Terminal(qemu, image, directory, link)
    await t.start()
    await t.do(SET_ADDRESS, bytes([1, 3, 7, 12]))
    await asyncio.sleep(1)
    await t.greet()
    assert (await t.do(STATUS))[:4] == bytes([1, 3, 7, 12])
    assert await t.state() == (NONE, 0, [])
    say("the Terminal has an address, and no keyboard")
    return link, t


async def main_way(link, t):
    k = Keyboard(link, "C4:F2:17:1A:1D:AA", t)
    mouse = Keyboard(link, "C4:F2:17:1A:1D:BB", t, MOUSE_MAP, appearance=0x03C2)
    busy = Keyboard(link, "C4:F2:17:1A:1D:CC", t)
    for each in (k, mouse, busy):
        await each.on()
    await mouse.advertise(True)
    await busy.advertise(False)
    await pair(t, k)
    say("it finds the keyboard, but not a mouse, nor a keyboard that calls for its own computer")
    await t.until(HERE)
    await t.do(STOP)
    await t.types(k, "merhaba")
    say("paired with six digits, and what is typed arrives")
    await mouse.silent()
    await busy.silent()

    await k.report(bytes([0, 0, 0x2A, 0, 0, 0, 0, 0]))
    await asyncio.sleep(1)
    await k.leave()  # with a key down
    await t.until(AWAY)
    t.typed = ""
    await asyncio.sleep(1)
    assert not t.typed
    before = time.monotonic()
    await k.advertise(False)
    await t.until(HERE)
    await t.types(k, "gene")
    say(f"it goes and comes back, {time.monotonic() - before - 0.3:.1f} s after a key is pressed")

    await t.stop()
    await asyncio.sleep(0.5)
    await t.start()
    await t.until(AWAY)
    await k.advertise(False)
    await t.until(HERE)
    await t.types(k, "sabah")
    say("the Terminal has lost power, and they still know each other")

    # Somebody with the same address who does not have the keys.
    await k.leave()
    await t.until(AWAY)
    link.remove_controller(k.controller)
    thief = Keyboard(link, "C4:F2:17:1A:1D:AA", t)
    await thief.on()
    await thief.advertise(False)
    t.typed = ""
    for _ in range(60):
        await asyncio.sleep(0.1)
        assert (await t.state())[0] == AWAY
        if thief.connection:
            try:
                await asyncio.wait_for(thief.device.notify_subscribers(thief.keys, bytes([0, 0, 4, 0, 0, 0, 0, 0]), force=True), 1)
            except Exception:  # the connection may end any time
                pass
    assert not t.typed
    say("somebody who pretends to be it is not listened to")
    await thief.silent()
    await thief.leave()
    link.remove_controller(thief.controller)
    link.add_controller(k.controller)
    await k.advertise(False)
    await t.until(HERE, 150)
    await t.types(k, "dondu")
    say("and the right one still is")


async def ours(link, t):
    k = Keyboard(link, "C4:F2:17:1A:1D:AA", t)
    await k.on()
    await pair(t, k)
    await t.until(HERE)
    await t.do(STOP)
    await t.types(k, "evet")
    return k


async def refused(link, t):
    k = await ours(link, t)
    for what, how in (("types other digits", {"wrong": True}), ("takes no digits", {"mute": True}),
                      ("can only be paired in the old way", {"old": True})):
        other = Keyboard(link, "C4:F2:17:1A:1D:DD", t, **how)
        await other.on()
        await pair(t, other)
        await t.until(REFUSED, 60)
        await t.do(STOP)
        await other.silent()
        await other.leave()
        link.remove_controller(other.controller)
        await k.silent()
        await k.advertise(False)
        await t.until(HERE)
        await t.types(k, "hala")
        say(f"a keyboard that {what} is refused, and ours is still there")

    odd = Keyboard(link, "C4:F2:17:1A:1D:EE", t, MOUSE_MAP)
    await odd.on()
    await pair(t, odd)
    await t.until(UNSUITABLE, 60)
    await t.do(STOP)
    say("a mouse that says it is a keyboard is found out")
    await odd.leave()
    link.remove_controller(odd.controller)


async def another(link, t):
    k = await ours(link, t)
    await k.leave()
    new = Keyboard(link, "00:11:22:33:44:55", t, COMBINED_MAP)
    await new.on()
    await pair(t, new)
    await t.until(HERE)
    await t.types(new, "baska")
    say("another one, with a mouse in it, takes its place")
    await k.advertise(False)
    await asyncio.sleep(3)
    assert not k.connection
    await k.silent()

    await new.leave()
    await t.until(AWAY)
    t.controller.dumb = True
    await new.advertise(False)
    await asyncio.sleep(5)
    t.controller.dumb = False
    await new.silent()
    await new.advertise(False)
    await t.until(HERE, 30)
    await t.types(new, "olur")
    say("the controller has stopped answering, and is started again")

    await t.do(FORGET)
    assert (await t.state())[0] == NONE
    await asyncio.sleep(1)
    await new.advertise(False)
    await asyncio.sleep(3)
    assert not new.connection and (await t.state())[0] == NONE
    await new.silent()
    await pair(t, k)
    await t.until(HERE)
    await t.types(k, "tamam")
    say("forgotten, and the first one paired once more")


async def on_and_off(link, t):
    k = await ours(link, t)
    for _ in range(15):
        await t.do(SEEK)
        await asyncio.sleep(0.1)
        await t.do(STOP)
    await t.until(HERE)
    await t.types(k, "son")
    await t.do(FORGET)
    for _ in range(15):  # Bluetooth is switched on and off each time
        await t.do(SEEK)
        await asyncio.sleep(0.1)
        await t.do(STOP)
    assert (await t.state())[0] == NONE
    assert t.resets <= 2, t.resets
    say("somebody who cannot make up their mind does no harm")


PARTS = {"way": main_way, "refused": refused, "another": another, "onoff": on_and_off}


async def main(qemu, image, directory, part):
    link, t = await begin(qemu, image, directory)
    try:
        await PARTS[part](link, t)
    finally:
        await t.stop()


if __name__ == "__main__":
    logging.basicConfig(format="%(relativeCreated)d:%(levelname)s:%(name)s:%(message)s", level=os.environ.get("LOG", "CRITICAL"))
    asyncio.run(main(*sys.argv[1:]))
