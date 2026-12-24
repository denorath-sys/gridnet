"""How plc-board.kicad_sch looks: where each part stands and how the lines run.

build_schematic.py says what is connected to what. Nothing here can change that:
Schematic.finish() stops if a line joins or leaves out something. Coordinates
are whole steps of 1.27mm, to the right and down from the corner of each part of
the sheet. Two-pin parts reach 3 steps to either side.
"""

from __future__ import annotations

from schematic import Schematic


def draw(s: Schematic) -> None:
    mains(s)
    supplies(s)
    modem(s)
    wifi(s)


def mains(s: Schematic) -> None:
    s.frame(10, 14, 150, 94, "1  Mains input and coupling to the power line")
    s.at("J1", 10, 32, 180, text="-3,-7")
    s.at("F1", 32, 20, 90)
    s.wire("J1.2", (18, 30), (18, 20), "F1.1")
    s.name("AC_L_IN", 19, 20)
    s.flag(18, 20)
    s.wire("F1.2", (98, 20), (98, 30), "U1.1")
    s.name("AC_L", 86, 20)
    s.flag(47, 20)
    s.wire("J1.1", (18, 32), (18, 44), (98, 44), (98, 34), "U1.2")
    s.name("AC_N", 86, 44)
    s.flag(24, 44)
    s.at("RV1", 40, 32)
    s.wire((40, 20), "RV1.1")
    s.wire("RV1.2", (40, 44))
    s.at("R22", 54, 32)
    s.wire((54, 20), "R22.1")
    s.wire("R22.2", (54, 44))
    s.at("U1", 114, 32, text="-14,-7")
    s.wire("U1.4", (130, 30))
    s.name("PSU_5V", 123, 30)
    s.wire("U1.3", (126, 34), (126, 37))
    s.power("GND", (126, 37))

    s.wire((70, 20), (70, 60), "C17.2")
    s.at("C17", 75, 60, 270)
    s.wire("C17.1", "L3.2")
    s.name("PLC_LINE_X1", 81, 60)
    s.at("L3", 96, 60, 270)
    s.wire("L3.1", "T1.10")
    s.name("PLC_LINE", 100, 60)
    s.at("D1", 86, 68, 270)
    s.wire((86, 60), "D1.1")
    s.wire("D1.2", (86, 76))
    s.wire((62, 44), (62, 76), (106, 76), (106, 68), "T1.7")
    s.name("AC_N", 64, 76)
    s.at("T1", 114, 64, text="-13,-10")
    s.wire("T1.1", (134, 60))
    s.name("PLC_COUPLING", 121, 60)
    s.wire("T1.4", (134, 68))
    s.name("ST_VSSA", 121, 68)

    s.dashes((114, 10), (114, 27))
    s.dashes((114, 37), (114, 57))
    s.dashes((114, 71), (114, 90))
    s.note(93, 85, "MAINS, 230 V", 2.0)
    s.note(117, 85, "isolated, can be touched", 2.0)
    s.note(3, 86, "F1 comes before everything. RV1 takes surges, R22 empties C17 when the\nplug is pulled. D1 is behind C17, where only the signal is.")


def supplies(s: Schematic) -> None:
    s.frame(166, 14, 158, 94, "2  Supplies: 5 V from two sources, 3.3 V, 12.6 V")
    # 5 V from the mains, and whether it is there
    s.wire((8, 20), "D5.2")
    s.name("PSU_5V", 8, 20)
    s.at("C1", 18, 28)
    s.wire((18, 20), "C1.1")
    s.power("GND", "C1.2")
    s.at("R29", 30, 26)
    s.wire((30, 20), "R29.1")
    s.at("R30", 30, 36)
    s.wire("R29.2", "R30.1")
    s.wire((30, 31), (40, 31))
    s.name("MAINS_OK", 32, 31)
    s.power("GND", "R30.2")
    s.at("D5", 42, 20, 180)
    s.wire("D5.1", "U3.3")
    s.power("+5V", (58, 20))
    s.flag(80, 20)
    # from the Terminal
    s.at("J4", 14, 66, text="-8,-20")
    s.wire("J4.A4", "D6.2")
    s.name("USB_5V", 27, 54)
    s.flag(36, 54)
    s.at("D6", 42, 54, 180)
    s.wire("D6.1", (50, 54), (50, 20))
    s.wire("J4.A5", (44, 58), "R9.1")
    s.name("USB_CC1", 27, 58)
    s.at("R9", 44, 70)
    s.wire("J4.B5", (34, 60), "R10.1")
    s.name("USB_CC2", 27, 60)
    s.at("R10", 34, 70)
    s.power("GND", "R9.2", "R10.2", "J4.A1", "J4.S1")
    # hold-up
    s.at("R11", 62, 28)
    s.wire((62, 20), "R11.1")
    s.at("D7", 73, 28, 270)
    s.wire((73, 20), "D7.1")
    s.wire("R11.2", (62, 34), (73, 34), "D7.2")
    s.name("SUPERCAP", 63, 34)
    s.at("C7", 62, 40)
    s.wire((62, 34), "C7.1")
    s.power("GND", "C7.2")
    # 3.3 V
    s.at("C20", 88, 28)
    s.wire((88, 20), "C20.1")
    s.power("GND", "C20.2")
    s.at("U3", 106, 20, text="-6,-7")
    s.power("GND", "U3.1")
    s.wire("U3.2", (134, 20))
    s.name("+3V3", 129, 20)
    s.at("C19", 118, 28)
    s.wire((118, 20), "C19.1")
    s.power("GND", "C19.2")
    # 12.6 V
    s.wire((78, 52), "L1.1")
    s.power("+5V", (78, 52))
    s.at("C8", 78, 60)
    s.wire((78, 52), "C8.1")
    s.power("GND", "C8.2")
    s.at("U5", 98, 62, text="-6,-7")
    s.wire((88, 52), (88, 64), "U5.4")
    s.wire((88, 60), "U5.5")
    s.at("L1", 98, 52, 90)
    s.wire("L1.2", "D8.2")
    s.name("BOOST_SW", 104, 52)
    s.wire("U5.1", (108, 60), (108, 52))
    s.power("GND", "U5.2")
    s.at("D8", 118, 52, 180)
    s.wire("D8.1", (152, 52))
    s.name("+12V", 147, 52)
    s.flag(134, 52)
    s.at("R12", 126, 58)
    s.wire((126, 52), "R12.1")
    s.at("R13", 126, 70)
    s.wire("R12.2", "R13.1")
    s.wire("U5.3", (126, 64))
    s.name("BOOST_FB", 106, 64)
    s.power("GND", "R13.2")
    s.at("C9", 137, 60)
    s.wire((137, 52), "C9.1")
    s.power("GND", "C9.2")
    s.at("C10", 147, 60)
    s.wire((147, 52), "C10.1")
    s.power("GND", "C10.2")
    s.note(56, 84, "MAINS_OK is 3 V as long as the mains supply works. J4 takes 5 V from the\nTerminal when the mains fail; C7 bridges the seconds until then.\n+12V is 12.6 V: 0.6 V x (1 + R12/R13).")


def modem(s: Schematic) -> None:
    s.frame(10, 114, 214, 200, "3  ST7580 modem: filters and amplifier after ST's AN4068")
    x, a = 62, 40  # U4's middle, and the line of PA_OUT and TXD
    s.at("U4", x, a + 28, text="16,-41")
    # digital side
    bus = x - 46
    rows = {0: ("R25", "ST_TXD"), 8: ("R6", "ST_RESETN"), 12: ("R27", "ST_T_REQ"), 16: ("R7", "ST_BR1"),
            20: ("R8", "ST_BR0"), 24: ("R26", "ST_TCK"), 28: ("R32", "ST_RSV31"), 32: ("R33", "ST_RSV42"),
            36: ("R34", "ST_RSV43"), 40: ("R35", "ST_RSV44"), 44: ("R36", "ST_RSV48")}
    for dy, (ref, net) in rows.items():
        s.at(ref, x - 38, a + dy, 270)
        s.wire((bus, a + dy), f"{ref}.2")
        s.wire(f"{ref}.1", (x - 16, a + dy))
        s.name(net, x - 29, a + dy)
    s.wire((bus, a - 8), (bus, a + 48), "U4.47")
    s.name("+3V3", bus, a - 8)
    s.wire((x - 29, a + 4), "U4.2")
    s.name("ST_RXD", x - 29, a + 4)
    s.wire((x - 29, a + 52), "U4.41")
    s.name("PLC_LED", x - 29, a + 52)
    s.at("Y1", x - 34, a + 62, 270)
    s.wire("U4.12", (x - 34, a + 58), "Y1.1")
    s.name("ST_XIN", x - 29, a + 58)
    s.wire("U4.13", (x - 34, a + 66), "Y1.2")
    s.name("ST_XOUT", x - 29, a + 66)
    # supply pins
    for pin, net in (("28", "+3V3"), ("24", "+12V"), ("11", "ST_VDD_A"), ("46", "ST_VDD_B"),
                     ("27", "ST_VDD_REG_1V8"), ("16", "ST_VDD_PLL"), ("17", "ST_VCCA")):
        px = s.parts["U4"].pin_pos(pin)[0] - 10
        s.wire(f"U4.{pin}", (px, a - 18))
        s.name(net, px, a - 18, up=True)
    s.power("GND", "U4.6")
    s.wire("U4.15", (x, a + 77), (x + 18, a + 77))
    s.wire("U4.25", (x + 4, a + 77))
    s.wire("U4.49", (x + 8, a + 77))
    s.name("ST_VSSA", x + 10, a + 77)
    s.wire("U4.18", (x + 25, a + 36))
    s.name("ST_VSSA", x + 17, a + 36)
    for pin, dy, net in (("21", 18, "ST_PA_IN_P"), ("20", 22, "ST_TX_OUT"), ("19", 28, "ST_RX_IN"), ("23", 32, "ST_CL")):
        s.wire(f"U4.{pin}", (x + 28, a + dy))
        s.name(net, x + 17, a + dy)
    # the amplifier in the chip and what sets its gain
    g, h, k = x + 36, x + 48, x + 62
    s.wire("U4.26", "C16.1")
    s.name("ST_PA_OUT", x + 17, a)
    s.wire("U4.22", (h, a + 12))
    s.name("ST_PA_IN_N", x + 17, a + 12)
    for ref, px, dy in (("R18", g, 6), ("C29", h, 6), ("R19", g, 18), ("C28", h, 18)):
        s.at(ref, px, a + dy)
        s.wire((px, a + dy - 6), f"{ref}.1")
        s.wire(f"{ref}.2", (px, a + dy + 6))
    s.wire((g, a + 24), (h, a + 24))
    s.name("ST_PA_GAIN", g + 1, a + 24)
    s.at("C27", g, a + 30)
    s.wire((g, a + 24), "C27.1")
    s.wire("C27.2", (g, a + 35), (h, a + 35))
    s.name("ST_VSSA", g + 1, a + 35)
    s.at("D9", k, a - 7, 270)
    s.wire((k, a), "D9.2")
    s.wire("D9.1", (k, a - 13))
    s.name("+12V", k, a - 13)
    s.at("D10", k, a + 7, 270)
    s.wire((k, a), "D10.1")
    s.wire("D10.2", (k, a + 13), (k + 9, a + 13))
    s.name("ST_VSSA", k + 1, a + 13)
    s.at("C16", x + 83, a, 90)
    s.wire("C16.2", (x + 102, a))
    s.name("PLC_COUPLING", x + 88, a)
    # current limit
    c = x + 82
    s.wire((c - 8, a + 22), (c + 10, a + 22))
    s.name("ST_CL", c - 8, a + 22)
    for ref, px in (("R14", c), ("C35", c + 10)):
        s.at(ref, px, a + 28)
        s.wire((px, a + 22), f"{ref}.1")
        s.wire(f"{ref}.2", (px, a + 34))
    s.wire((c, a + 34), (c + 10, a + 34))
    s.name("ST_VSSA", c + 1, a + 34)
    # transmit filter
    t, v = a + 56, a + 68
    s.wire((92, t), "C25.1")
    s.name("ST_TX_OUT", 92, t)
    s.at("C25", 106, t, 90)
    s.wire("C25.2", "R15.1")
    s.name("ST_TX_BIAS", 114, t)
    s.at("R23", 113, t - 6)
    s.wire("R23.2", (113, t))
    s.wire("R23.1", (113, t - 11))
    s.name("+12V", 113, t - 11)
    s.at("R15", 128, t, 90)
    s.wire("R15.2", "R16.1")
    s.name("ST_TX_FILT", 136, t)
    s.at("R16", 150, t, 90)
    s.wire("R16.2", "R17.1")
    s.name("ST_PA_SK", 158, t)
    s.at("C13", 157, t - 6, 180)
    s.wire("C13.1", (157, t))
    s.wire("C13.2", (157, t - 11), (167, t - 11))
    s.name("ST_PA_OUT", 158, t - 11)
    s.at("R17", 171, t, 90)
    s.wire("R17.2", (189, t))
    s.name("ST_PA_IN_P", 179, t)
    for ref, px in (("R24", 113), ("C12", 135), ("C14", 178)):
        s.at(ref, px, t + 6)
        s.wire((px, t), f"{ref}.1")
        s.wire(f"{ref}.2", (px, v))
    s.wire((113, v), (187, v))
    s.name("ST_VSSA", 180, v)
    s.note(92, t - 14, "Transmit filter", 2.0)
    # receive filter
    r, w = a + 88, a + 100
    s.wire((92, r), "R20.1")
    s.name("PLC_COUPLING", 92, r)
    s.at("R20", 109, r, 90)
    s.wire("R20.2", "C24.1")
    s.name("PLC_RX", 113, r)
    for ref, px, rot in (("D11", 121, 270), ("L2", 137, 0), ("C15", 149, 0)):
        s.at(ref, px, r + 6, rot)
        s.wire((px, r), f"{ref}.1")
        s.wire(f"{ref}.2", (px, w))
    s.wire((121, w), (158, w))
    s.name("ST_VSSA", 150, w)
    s.at("C24", 160, r, 90)
    s.wire("C24.2", (174, r))
    s.name("ST_RX_IN", 165, r)
    s.note(92, r - 5, "Receive filter", 2.0)
    # capacitors at the supply pins
    d = a + 114
    s.note(6, d - 5, "At the supply pins of U4", 2.0)

    def bank(x0, y, net, caps, ground, end=0, flag=0):
        s.wire((x0, y), (max(end, caps[-1][1]), y))
        s.name(net, x0, y)
        for ref, px in caps:
            s.at(ref, px, y + 6)
            s.wire((px, y), f"{ref}.1")
            if ground == "GND":
                s.power("GND", f"{ref}.2")
            else:
                s.wire(f"{ref}.2", (px, y + 11))
        if ground != "GND":
            s.wire((caps[0][1], y + 11), (caps[-1][1], y + 11))
            s.name(ground, caps[0][1] + 1, y + 11)
        if flag:
            s.flag(flag, y)

    bank(8, d, "+3V3", [("C23", 14), ("C30", 25), ("C31", 36)], "GND")
    bank(52, d, "ST_VDD_A", [("C2", 62)], "GND", flag=66, end=73)
    s.at("FB2", 76, d, 90)
    s.wire("FB2.2", (82, d))
    bank(82, d, "ST_VDD_PLL", [("C5", 94), ("C33", 105)], "ST_VSSA", flag=100)
    bank(120, d, "ST_VDD_B", [("C3", 131)], "GND", flag=134, end=134)
    bank(146, d, "ST_VDD_REG_1V8", [("C4", 162), ("C32", 173)], "GND", flag=168)
    d += 24
    bank(8, d, "+12V", [("C11", 14), ("C26", 25)], "ST_VSSA")
    bank(52, d, "ST_VCCA", [("C6", 62), ("C34", 73)], "ST_VSSA", flag=68)
    s.at("FB1", 112, d, 90)
    s.wire((92, d), "FB1.1")
    s.name("ST_VSSA", 92, d)
    s.flag(102, d)
    s.wire("FB1.2", (119, d), (119, d + 3))
    s.power("GND", (119, d + 3))
    s.note(127, d + 2, "ST_VSSA is the modem's own ground. FB1 is its only way to GND.\nU4: pin 28 stands for 3, 28, 34; pin 6 for 6, 14, 33, 45; pin 15 for 15, 35.")


def wifi(s: Schematic) -> None:
    s.frame(230, 114, 158, 92, "4  Wi-Fi module, programming header and lights")
    x, y = 68, 40
    s.at("U2", x, y, text="2,-17")
    s.wire((18, 14), (98, 14))
    s.name("+3V3", 18, 14)
    s.wire((x, 14), "U2.3")
    for ref, px, dy, net in (("R21", 46, -10, "ESP_IO2"), ("R5", 36, -4, "ESP_IO9"), ("R4", 26, 2, "ESP_EN")):
        s.at(ref, px, 20, 180)
        s.wire((px, 14), f"{ref}.2")
        s.wire(f"{ref}.1", (px, y + dy), (x - 14, y + dy))
        s.name(net, px + 1, y + dy)
    s.at("C18", 26, 48)
    s.wire((26, y + 2), "C18.1")
    s.power("GND", "C18.2", "U2.1")
    for pin, dy, net in (("31", 8, "ESP_U0TXD"), ("30", 10, "ESP_U0RXD")):
        s.wire((x - 26, y + dy), f"U2.{pin}")
        s.name(net, x - 26, y + dy)
    for ref, px in (("C22", 87), ("C21", 98)):
        s.at(ref, px, 19)
        s.wire((px, 14), f"{ref}.1")
        s.power("GND", f"{ref}.2")
    for pin, dy, net in (("6", -10, "MAINS_OK"), ("18", -6, "ST_TXD"), ("19", -4, "ST_RXD"),
                         ("20", -2, "ST_RESETN"), ("21", 0, "ST_T_REQ")):
        s.wire(f"U2.{pin}", (x + 25, y + dy))
        s.name(net, x + 15, y + dy)
    # lights
    s.wire("U2.22", "R3.2")
    s.name("WIFI_LED_GPIO", x + 15, y + 4)
    s.at("R28", 102, 36, 180)
    s.wire("R28.1", (102, 44))
    s.wire("R28.2", (102, 30))
    s.name("+3V3", 102, 30)
    s.at("R3", 114, 44, 270)
    s.wire("R3.1", "D4.1")
    s.name("WIFI_LED_CTRL", 118, 44)
    s.at("D4", 136, 44)
    s.wire("D4.2", (143, 44), (143, 41))
    s.power("+5V", (143, 41), (100, 57))
    s.wire((100, 57), (100, 60), "D2.2")
    s.at("D2", 107, 60, 180, text="T")
    s.wire("D2.1", "R1.1")
    s.name("PWR_LED_R", 112, 60)
    s.at("R1", 126, 60, 90)
    s.wire("R1.2", (134, 60), (134, 62))
    s.wire((94, 74), "D3.2")
    s.name("PLC_LED", 94, 74)
    s.at("D3", 107, 74, 180, text="T")
    s.wire("D3.1", "R2.1")
    s.name("PLC_LED_R", 112, 74)
    s.at("R2", 126, 74, 90)
    s.wire("R2.2", (134, 74), (134, 76))
    s.power("GND", (134, 62), (134, 76))
    # programming header
    s.at("J2", 12, 72, mirror=True, text="-3,-10")
    for pin, net in (("1", "ESP_U0TXD"), ("2", "ESP_U0RXD"), ("4", "+3V3"), ("5", "ESP_IO9"), ("6", "ESP_EN")):
        px, py = s.parts["J2"].pin_pos(pin)
        s.wire(f"J2.{pin}", (28, py - 114))
        s.name(net, 17, py - 114)
    s.wire("J2.3", (32, 72))
    s.power("GND", (32, 72))
    s.note(42, 71, "To write a program: IO9 to GND,\nthen EN to GND for a moment.\nPin 1 of U2 stands for its 22 GND pins.")
