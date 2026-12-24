"""Write ../keyboard-board.kicad_sch: 65 switches in a matrix of 8 by 8, their lights, and the controller."""

import common  # noqa: F401  (the path)
from layout import switches
from schematic import Schematic

R0603, C0603, C0805 = "Resistor_SMD:R_0603_1608Metric", "Capacitor_SMD:C_0603_1608Metric", "Capacitor_SMD:C_0805_2012Metric"


def header(n):
    return f"Connector_PinHeader_2.54mm:PinHeader_1x{n:02}_P2.54mm_Vertical"


def build():
    sch = Schematic("GRIDNET Keyboard Board", open("../gridnet_parts.kicad_sym", encoding="utf-8").read(), project_name="keyboard-board")

    for i, (number, key, legend, _x, _y) in enumerate(switches()):
        x, y = 25.4 + (i % 13) * 43.18, 30.48 + (i // 13) * 48.26
        row, column = f"ROW{key // 8}", f"COL{key % 8}"
        sw = sch.place("Switch:SW_Push", "SW", legend, x, y, "gridnet_footprints:SW_Kailh_PG1350_LED", ref=f"SW{number}")
        sch.net(sw, "2", row, stub=2.54)
        sch.net(sw, "1", f"KEY{key}", stub=2.54)
        if number <= 64:  # the second switch of the space bar shares the diode of the first
            d = sch.place("Device:D", "D", "1N4148W", x, y + 12.7, "Diode_SMD:D_SOD-123", ref=f"D{number}")
            sch.net(d, "2", f"KEY{key}", stub=2.54)
            sch.net(d, "1", column, stub=2.54)
        led = sch.place("Device:LED", "D", "amber 605nm", x, y + 25.4, "LED_SMD:LED_0603_1608Metric", ref=f"D{100 + number}")
        sch.net(led, "1", "LIGHT_K", stub=2.54)
        sch.net(led, "2", f"LIGHT{number}", stub=2.54)
        r = sch.place("Device:R", "R", "3.3k", x + 15.24, y + 20.32, R0603, ref=f"R{number}")
        sch.power_pin(r, "1", "+3V3")
        sch.net(r, "2", f"LIGHT{number}", stub=2.54)

    u = sch.place("gridnet_parts:CH32V203K8T6", "U", "CH32V203K8T6", 127, 335.28, ref="U1")
    for pin in ("1", "17", "5"):
        sch.power_pin(u, pin, "+3V3")
    for pin in ("16", "32"):
        sch.power_pin(u, pin, "GND")
    for i in range(8):
        sch.net(u, str(6 + i), f"ROW{i}")
    for i, pin in enumerate(("14", "15", "26", "27", "28", "29", "30", "18")):
        sch.net(u, pin, f"COL{i}")
    for pin, net in (("4", "NRST"), ("31", "BOOT0"), ("19", "KBD_TX"), ("20", "KBD_RX"), ("23", "SWDIO"), ("24", "SWCLK")):
        sch.net(u, pin, net)
    for pin in ("21", "22", "25", "2", "3"):
        sch.no_connect(u, pin)

    # Straight cables: the same order as J10 and J11 of the Main Board.
    j1 = sch.place("Connector_Generic:Conn_01x04", "J", "TO_MAIN_J10", 228.6, 304.8, header(4), ref="J1")
    sch.pwr_flag(j1, "1", "+3V3")
    sch.power_pin(j1, "2", "GND")
    sch.net(j1, "3", "KBD_RX")
    sch.net(j1, "4", "KBD_TX")
    j2 = sch.place("Connector_Generic:Conn_01x02", "J", "TO_MAIN_J11", 228.6, 330.2, header(2), ref="J2")
    sch.net(j2, "1", "+3V3")
    sch.net(j2, "2", "LIGHT_K")
    j3 = sch.place("Connector_Generic:Conn_01x05", "J", "DEBUG", 228.6, 355.6, header(5), ref="J3")
    for pin, net in (("1", "+3V3"), ("3", "SWDIO"), ("4", "SWCLK"), ("5", "NRST")):
        sch.net(j3, pin, net)
    sch.power_pin(j3, "2", "GND")
    sch.bare_pwr_flag(200.66, 375.92, "GND")
    sch.place_power("GND", 200.66, 375.92)
    sch.place_power("+3V3", *j2.pin_sheet_pos("1"))

    tx = sch.place("Device:R", "R", "10k", 266.7, 304.8, R0603, ref="R66")  # while U1 starts, the line would float
    sch.power_pin(tx, "1", "+3V3")
    sch.net(tx, "2", "KBD_TX")
    boot = sch.place("Device:R", "R", "10k", 287.02, 304.8, R0603, ref="R67")
    sch.net(boot, "1", "BOOT0")
    sch.power_pin(boot, "2", "GND")
    for i, (value, net, footprint) in enumerate((("100nF", "+3V3", C0603), ("100nF", "+3V3", C0603), ("100nF", "+3V3", C0603),
                                                 ("10uF", "+3V3", C0805), ("100nF", "NRST", C0603))):
        c = sch.place("Device:C", "C", value, 266.7 + 20.32 * i, 340.36, footprint, ref=f"C{i + 1}")
        sch.net(c, "1", net)
        sch.power_pin(c, "2", "GND")
    for i in range(1, 10):
        sch.place("Mechanical:MountingHole", "H", "M2.5", 393.7 + 12.7 * i, 340.36, "MountingHole:MountingHole_2.7mm_M2.5", ref=f"H{i}")
    return sch


if __name__ == "__main__":
    with open("../keyboard-board.kicad_sch", "w", encoding="utf-8") as f:
        f.write(build().render())
    print("wrote ../keyboard-board.kicad_sch")
