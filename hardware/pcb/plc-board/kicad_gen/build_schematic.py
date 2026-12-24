"""Build hardware/pcb/plc-board/plc-board.kicad_sch -- the PLC/Power Board
(BOM's "Board 1", the PLC Adapter's PCB) schematic, wired per the net plan
in this directory's README.md.

It has everything the Adapter does electrically: fuse, varistor and AC-DC
supply (HLK-5M05), the Terminal's 5V inlet with the source ORing, the
supercapacitor, the 5V->12V boost for the ST7580's VCC, the ST7580 with its
transmit and receive filters and the coupling to the mains, the ESP32-C3-MINI-1
and the LEDs. The circuit around the ST7580 follows ST's application note
AN4068, figures 4 to 6, with the filter values moved to GRIDNET's band; see
docs/plc-coupling.md. check_netlist.py holds what must not be broken here.

There is no inverter and no 24V on the wire: docs/plc-adapter-power.md.
"""

from __future__ import annotations

import schematic
from schematic import Schematic

PROJECT = "plc-board"


def build() -> Schematic:
    lib_text = open("../gridnet_parts.kicad_sym", encoding="utf-8").read()
    sch = Schematic("GRIDNET PLC/Power Board", lib_text, project_name=PROJECT)

    # ------------------------------------------------------------------ #
    # Mains input + protection: docs/electrical-safety.md
    # ------------------------------------------------------------------ #

    mains = sch.place(
        "Connector_Generic:Conn_01x02", "J", "MAINS_L_N", 30, 30,
        footprint_override="TerminalBlock:TerminalBlock_Wuerth_691311400102_P7.62mm",
        ref="J1",
    )
    sch.pwr_flag(mains, "2", "AC_L_IN")  # externally sourced from the wall outlet
    sch.pwr_flag(mains, "1", "AC_N")
    # A Schuko plug goes in either way round, so "L" and "N" are names for the
    # two wires and no more. F1 clears a short between them; there is no PE.

    # F1 comes before everything else on the board. RV1 fails short, and the
    # HLK-5M05's datasheet calls a fuse and a varistor "basic protective
    # circuits (must be connected)" and names a 1 A / 250 VAC slow-blow part.
    # 5x20 mm ceramic, so the 1500 A breaking capacity suits a wall socket; a
    # glass fuse of this size breaks 35 A.
    fuse = sch.place("Device:Fuse", "F", "T1AH 250V", 40, 20,
                     footprint_override="Fuse:Fuseholder_Cylinder-5x20mm_Stelvio-Kontek_PTF78_Horizontal_Open", ref="F1")
    sch.net(fuse, "1", "AC_L_IN")
    sch.net(fuse, "2", "AC_L")
    sch.bare_pwr_flag(45, 15, "AC_L")  # the wall outlet again, through F1

    # S20K275: "S20" = 20mm disc; closest real KiCad footprint is the
    # 21.5mm/10mm-pitch one (no exact-20mm option in the bundled library).
    mov = sch.place("Device:Varistor", "RV", "S20K275", 55, 40, footprint_override="Varistor:RV_Disc_D21.5mm_W7.5mm_P10mm", ref="RV1")
    sch.net(mov, "1", "AC_L")
    sch.net(mov, "2", "AC_N")

    # Bleeder. C17 holds the mains peak after the plug is pulled, and the
    # plug's pins can be touched. 1M x 150nF = 0.15 s, so it is below 60 V
    # within 0.3 s. One high-voltage part (1600 V) and not an ordinary 0207
    # resistor, which is rated for less than the mains peak plus a surge.
    bleed = sch.place("Device:R", "R", "1M VR25", 70, 25, footprint_override="Resistor_THT:R_Axial_DIN0207_L6.3mm_D2.5mm_P10.16mm_Horizontal", ref="R22")
    sch.net(bleed, "1", "AC_L")
    sch.net(bleed, "2", "AC_N")

    # ------------------------------------------------------------------ #
    # AC-DC supply: HLK-5M05, isolated 230VAC -> 5VDC. -Vout becomes this
    # board's logic ground (GND) -- galvanically separate from AC_L/AC_N,
    # per docs/electrical-safety.md's "no direct electrical connection"
    # requirement (isolation is inside the HLK module itself).
    # ------------------------------------------------------------------ #

    psu = sch.place(
        "Converter_ACDC:HLK-5M05", "U", "HLK-5M05", 90, 30,
        footprint_override="Converter_ACDC:Converter_ACDC_Hi-Link_HLK-5Mxx",
        ref="U1",
    )
    sch.net(psu, "1", "AC_L")
    sch.net(psu, "2", "AC_N")
    sch.net(psu, "4", "PSU_5V")
    sch.power_pin(psu, "3", "GND")
    psu_cout = sch.place("Device:C", "C", "220uF", 90, 45, footprint_override="Capacitor_THT:CP_Radial_D8.0mm_P3.50mm", ref="C1")
    sch.net(psu_cout, "1", "PSU_5V")
    sch.power_pin(psu_cout, "2", "GND")

    # ------------------------------------------------------------------ #
    # Terminal power inlet + source ORing (see docs/plc-adapter-power.md)
    #
    # This adapter has no battery. When the grid fails the HLK-5M05 stops,
    # so the Terminal supplies 5V over a detachable USB-C cable instead --
    # see that document for why the energy store lives in the Terminal
    # rather than here, and what that costs.
    #
    # The two sources are ORed with Schottky diodes rather than an
    # ideal-diode controller, consistent with this BOM's price point. The
    # ~0.3V drop leaves ~4.7V, above the boost's input minimum and still
    # enough headroom for the AMS1117 at the ~100mA it supplies.
    #
    # Safety note: this connector sits on the HLK-5M05's isolated secondary,
    # which is also this board's GND. The user handles this cable, so the
    # isolation barrier docs/electrical-safety.md calls non-negotiable is
    # what stands between them and the mains side.
    # ------------------------------------------------------------------ #

    usb = sch.place(
        "Connector:USB_C_Receptacle_USB2.0_14P", "J", "TERMINAL_5V_IN", 30, 60,
        footprint_override="Connector_USB:USB_C_Receptacle_HRO_TYPE-C-31-M-12",
        ref="J4",
    )
    sch.pwr_flag(usb, "A4", "USB_5V")  # externally sourced -- the Terminal's +5V rail
    for p in ("B4", "A9", "B9"):
        sch.net(usb, p, "USB_5V")
    for p in ("A1", "B1", "A12", "B12", "S1"):
        sch.power_pin(usb, p, "GND")
    # Fixed 5.1k "UFP sink" strapping, same as the Terminal's own inlet.
    # This port only ever takes power; there is no USB data on this board.
    cc1 = sch.place("Device:R", "R", "5.1k", 20, 75, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R9")
    sch.net(usb, "A5", "USB_CC1")
    sch.net(cc1, "1", "USB_CC1")
    sch.power_pin(cc1, "2", "GND")
    cc2 = sch.place("Device:R", "R", "5.1k", 40, 75, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R10")
    sch.net(usb, "B5", "USB_CC2")
    sch.net(cc2, "1", "USB_CC2")
    sch.power_pin(cc2, "2", "GND")
    for p in ("A6", "B6", "A7", "B7"):
        sch.no_connect(usb, p)  # D+/D- -- power-only inlet, no USB data on this board

    or_psu = sch.place("Device:D_Schottky", "D", "SS34", 70, 60, footprint_override="Diode_SMD:D_SMA", ref="D5")
    # KiCad's diode symbols and footprints number the cathode 1 and the anode
    # 2. Every diode on this sheet had the two swapped up to REV 0.9.
    sch.net(or_psu, "2", "PSU_5V")
    sch.net(or_psu, "1", "+5V")
    # Tells the ESP32-C3 whether mains is there: PSU_5V is ahead of D5, so the
    # Terminal's cable and the supercapacitor do not reach it. 5V -> 2.98V.
    ac_top = sch.place("Device:R", "R", "68k", 55, 85, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R29")
    ac_bot = sch.place("Device:R", "R", "100k", 65, 85, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R30")
    sch.net(ac_top, "1", "PSU_5V")
    sch.net(ac_top, "2", "MAINS_OK")
    sch.net(ac_bot, "1", "MAINS_OK")
    sch.power_pin(ac_bot, "2", "GND")
    or_usb = sch.place("Device:D_Schottky", "D", "SS34", 70, 70, footprint_override="Diode_SMD:D_SMA", ref="D6")
    sch.net(or_usb, "2", "USB_5V")
    sch.net(or_usb, "1", "+5V")
    # +5V used to be driven straight off the HLK-5M05's output pin. Now both
    # sources reach it through the ORing diodes, which are passive, so no
    # power-output pin sits on the net any more even though it is genuinely
    # driven from two directions. Flagged rather than left as a false error.
    sch.bare_pwr_flag(85, 80, "+5V")

    # ------------------------------------------------------------------ #
    # Supercapacitor hold-up
    #
    # Its job is not to keep the adapter running -- it is to keep the
    # ESP32-C3 alive long enough to tell the Terminal over Wi-Fi that mains
    # has gone, so the Terminal can put "connect the adapter cable" on
    # screen. The AMS1117 is what ends it: 3.3V needs about 4.3V in, and the
    # module still runs at 3.0V. See docs/plc-adapter-power.md.
    #
    # C7 is a pair of cells with a low series resistance (0.16 ohm). A 5.5V
    # coin type has some 30 ohm and could not carry the ESP32-C3's 350mA.
    #
    # It charges through R11 and discharges into
    # the rail through D7, so the resistor is not in the discharge path.
    # ------------------------------------------------------------------ #

    sc_r = sch.place("Device:R", "R", "100R", 100, 60, footprint_override="Resistor_SMD:R_1206_3216Metric", ref="R11")
    sch.net(sc_r, "1", "+5V")
    sch.net(sc_r, "2", "SUPERCAP")
    # 100R: 47 mA at first, 0.22 W, inside a 1206's rating however long the
    # charge takes (some 6 minutes). At 10R it began at 2.2 W.
    supercap = sch.place(
        "Device:C_Polarized", "C", "1.5F 5.4V", 100, 72,
        footprint_override="gridnet_footprints:CP_Eaton_PHV-5R4V155-R",
        ref="C7",
    )
    sch.net(supercap, "1", "SUPERCAP")
    sch.power_pin(supercap, "2", "GND")
    sc_d = sch.place("Device:D_Schottky", "D", "SS34", 115, 60, footprint_override="Diode_SMD:D_SMA", ref="D7")
    sch.net(sc_d, "2", "SUPERCAP")
    sch.net(sc_d, "1", "+5V")

    # ------------------------------------------------------------------ #
    # 5V -> 12V boost for the ST7580's VCC rail
    #
    # The ST7580 needs 8-18V on VCC for its power amplifier and internal
    # analog regulator (datasheet DocID022644 Rev 2: 8/13/18 V min/typ/max,
    # UVLO 6.1-7.5V). 12V sits mid-window and well clear of the lockout.
    #
    # MT3608 is a real KiCad library part, not a custom symbol. Values come
    # from its own datasheet: VREF = 0.6V and VOUT = VREF*(1 + R1/R2), so 12V
    # needs R1/R2 near 19 -- 20k/1k gives 12.6V, and unlike 19.1k everybody has it. Recommended inductor is
    # 4.7-22uH with 22uF ceramic in and out. It is an asynchronous boost, so
    # the rectifier (D8) is external.
    # ------------------------------------------------------------------ #

    boost = sch.place("Regulator_Switching:MT3608", "U", "MT3608", 140, 60, ref="U5")
    sch.power_pin(boost, "5", "+5V")   # IN
    sch.power_pin(boost, "2", "GND")   # GND
    sch.net(boost, "4", "+5V")         # EN -- tied to VIN for automatic startup, per the datasheet pin table
    sch.net(boost, "1", "BOOST_SW")
    boost_l = sch.place("Device:L", "L", "22uH", 130, 50, footprint_override="Inductor_SMD:L_6.3x6.3_H3", ref="L1")
    sch.net(boost_l, "1", "+5V")
    sch.net(boost_l, "2", "BOOST_SW")
    boost_d = sch.place("Device:D_Schottky", "D", "SS34", 155, 50, footprint_override="Diode_SMD:D_SMA", ref="D8")
    sch.net(boost_d, "2", "BOOST_SW")
    sch.net(boost_d, "1", "+12V")
    # +12V reaches the rail through D8, a passive part, so nothing on this
    # sheet looks like a power *output* to ERC even though the rail is
    # genuinely driven. Flagged rather than left as a false error.
    sch.bare_pwr_flag(160, 40, "+12V")
    boost_cin = sch.place("Device:C", "C", "22uF", 125, 70, footprint_override="Capacitor_SMD:C_1206_3216Metric", ref="C8")
    sch.net(boost_cin, "1", "+5V")
    sch.power_pin(boost_cin, "2", "GND")
    boost_cout = sch.place("Device:C", "C", "22uF", 170, 65, footprint_override="Capacitor_SMD:C_1206_3216Metric", ref="C9")
    sch.net(boost_cout, "1", "+12V")
    sch.power_pin(boost_cout, "2", "GND")
    # Bulk on the 12V rail rides transmit bursts so the supply is sized for
    # average draw rather than the PA's peak -- see docs/plc-adapter-power.md.
    boost_bulk = sch.place(
        "Device:C", "C", "100uF", 180, 65,
        footprint_override="Capacitor_THT:CP_Radial_D6.3mm_P2.50mm", ref="C10",
    )
    sch.net(boost_bulk, "1", "+12V")
    sch.power_pin(boost_bulk, "2", "GND")
    fb_top = sch.place("Device:R", "R", "20k", 165, 75, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R12")
    sch.net(fb_top, "1", "+12V")
    sch.net(fb_top, "2", "BOOST_FB")
    fb_bot = sch.place("Device:R", "R", "1k", 165, 85, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R13")
    sch.net(fb_bot, "1", "BOOST_FB")
    sch.power_pin(fb_bot, "2", "GND")
    sch.net(boost, "3", "BOOST_FB")   # FB

    # ------------------------------------------------------------------ #
    # Status LEDs (Power / PLC / Wi-Fi, per hardware/bom.md's PLC Adapter
    # line items)
    # ------------------------------------------------------------------ #

    pwr_led = sch.place("Device:LED", "D", "LED (green)", 120, 25, footprint_override="LED_THT:LED_D5.0mm", ref="D2")
    pwr_led_r = sch.place("Device:R", "R", "1k", 120, 35, footprint_override="Resistor_THT:R_Axial_DIN0207_L6.3mm_D2.5mm_P10.16mm_Horizontal", ref="R1")
    sch.power_pin(pwr_led, "2", "+5V")
    sch.net(pwr_led, "1", "PWR_LED_R")
    sch.net(pwr_led_r, "1", "PWR_LED_R")
    sch.power_pin(pwr_led_r, "2", "GND")

    plc_led = sch.place("Device:LED", "D", "LED (amber)", 140, 25, footprint_override="LED_THT:LED_D5.0mm", ref="D3")
    # Lit by PL_TX_ON itself: high while the modem transmits, up to 4 mA.
    plc_led_r = sch.place("Device:R", "R", "330R", 140, 35, footprint_override="Resistor_THT:R_Axial_DIN0207_L6.3mm_D2.5mm_P10.16mm_Horizontal", ref="R2")
    sch.net(plc_led, "2", "PLC_LED")
    sch.net(plc_led, "1", "PLC_LED_R")
    sch.net(plc_led_r, "1", "PLC_LED_R")
    sch.power_pin(plc_led_r, "2", "GND")

    # Wi-Fi LED is GPIO-driven (ESP32 IO8), not hardwired, so firmware can
    # blink it for real Wi-Fi status -- unlike Power (always-on) and PLC
    # (driven directly by the ST7580's own activity pin).
    wifi_led = sch.place("Device:LED", "D", "LED (blue)", 160, 25, footprint_override="LED_THT:LED_D5.0mm", ref="D4")
    wifi_led_r = sch.place("Device:R", "R", "330R", 160, 35, footprint_override="Resistor_THT:R_Axial_DIN0207_L6.3mm_D2.5mm_P10.16mm_Horizontal", ref="R3")
    sch.net(wifi_led_r, "1", "WIFI_LED_CTRL")
    sch.net(wifi_led, "1", "WIFI_LED_CTRL")
    sch.power_pin(wifi_led, "2", "+5V")
    sch.net(wifi_led_r, "2", "WIFI_LED_GPIO")

    # ------------------------------------------------------------------ #
    # ESP32-C3-MINI-1 -- Wi-Fi AP for the Terminal connection, UART host
    # for the ST7580, and GPIO control for the status LEDs
    # ------------------------------------------------------------------ #

    esp = sch.place("gridnet_parts:ESP32-C3-MINI-1", "U", "ESP32-C3-MINI-1", 200, 55, ref="U2")
    sch.net(esp, "3", "+3V3")
    for p in ("1", "2", "11", "14", "36", "37", "38", "39", "40", "41", "42",
              "43", "44", "45", "46", "47", "48", "49", "50", "51", "52", "53"):
        sch.power_pin(esp, p, "GND")
    en_r = sch.place("Device:R", "R", "10k", 185, 40, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R4")
    sch.net(esp, "8", "ESP_EN")
    sch.net(en_r, "1", "ESP_EN")
    sch.net(en_r, "2", "+3V3")
    boot_r = sch.place("Device:R", "R", "10k", 215, 40, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R5")
    sch.net(esp, "23", "ESP_IO9")
    sch.net(boot_r, "1", "ESP_IO9")
    sch.net(boot_r, "2", "+3V3")
    # IO2 must be high for the module to start at all (datasheet, "Boot
    # Configurations"), and it has no pull-up inside.
    io2_r = sch.place("Device:R", "R", "10k", 230, 40, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R21")
    sch.net(esp, "5", "ESP_IO2")
    sch.net(io2_r, "1", "ESP_IO2")
    sch.net(io2_r, "2", "+3V3")

    ldo = sch.place("Regulator_Linear:AMS1117-3.3", "U", "AMS1117-3.3", 175, 55, ref="U3")
    sch.power_pin(ldo, "3", "+5V")
    sch.power_pin(ldo, "1", "GND")
    sch.net(ldo, "2", "+3V3")

    # EN rises 10 ms after the supply (Espressif's hardware design guidelines:
    # 10k and 1uF). The AMS1117 needs C19 to be stable and asks for a tantalum
    # capacitor: a ceramic one has too little series resistance.
    C0603 = "Capacitor_SMD:C_0603_1608Metric"
    C0805 = "Capacitor_SMD:C_0805_2012Metric"
    for i, (ref, value, net, footprint) in enumerate([
        ("C18", "1uF", "ESP_EN", C0603),                    # U2 EN
        ("C19", "22uF 10V tantalum", "+3V3", "Capacitor_Tantalum_SMD:CP_EIA-3528-21_Kemet-B"),  # U3 output
        ("C20", "10uF", "+5V", C0805),                      # U3 input
        ("C21", "10uF", "+3V3", C0805),                     # U2 supply
        ("C22", "100nF", "+3V3", C0603),                    # U2 supply
    ]):
        symbol = "Device:C_Polarized" if ref == "C19" else "Device:C"
        cap = sch.place(symbol, "C", value, 60 + 20 * i, 270, footprint_override=footprint, ref=ref)
        if net == "+5V":
            sch.power_pin(cap, "1", net)
        else:
            sch.net(cap, "1", net)
        sch.power_pin(cap, "2", "GND")

    # ESP32 <-> ST7580 UART (host side)
    sch.net(esp, "18", "ST_TXD")   # IO4, ESP RX <- ST7580 TXD
    sch.net(esp, "19", "ST_RXD")   # IO5, ESP TX -> ST7580 RXD
    sch.net(esp, "20", "ST_RESETN")  # IO6
    sch.net(esp, "21", "ST_T_REQ")   # IO7

    sch.net(esp, "22", "WIFI_LED_GPIO")  # IO8, sinks current to light WIFI_LED (active-low)
    # IO8 has to be high for the ROM's download mode, and has no pull-up of
    # its own. D4 alone would hold it at some 2.3V.
    io8_r = sch.place("Device:R", "R", "10k", 245, 40, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R28")
    sch.net(io8_r, "1", "WIFI_LED_GPIO")
    sch.net(io8_r, "2", "+3V3")
    sch.net(esp, "6", "MAINS_OK")  # IO3
    for p in ("12", "13", "16"):
        sch.no_connect(esp, p)  # IO0, IO1, IO10 -- spare GPIOs
    for p in ("26", "27"):
        sch.no_connect(esp, p)  # IO18/USB_D-, IO19/USB_D+ -- no USB connector on this board

    # UART0 (U0RXD/U0TXD) flashing header -- without this or a USB
    # connector, there would be no way to program the ESP32 at all. IO9 and EN
    # are on it too: the first flash needs IO9 at GND while EN rises, and both
    # were on pads under the module's edge only.
    prog = sch.place(
        "Connector_Generic:Conn_01x06", "J", "ESP32_UART0_PROGRAMMING", 200, 20,
        footprint_override="Connector_PinHeader_2.54mm:PinHeader_1x06_P2.54mm_Vertical",
        ref="J2",
    )
    sch.net(esp, "31", "ESP_U0TXD")
    sch.net(prog, "1", "ESP_U0TXD")
    sch.net(esp, "30", "ESP_U0RXD")
    sch.net(prog, "2", "ESP_U0RXD")
    sch.power_pin(prog, "3", "GND")
    sch.net(prog, "4", "+3V3")
    sch.net(prog, "5", "ESP_IO9")
    sch.net(prog, "6", "ESP_EN")

    # ------------------------------------------------------------------ #
    # ST7580. Its VDDIO is +3V3, not +5V: the datasheet allows 3.3V to 5V, and
    # the ESP32-C3 on the other end is a 3.3V part whose pins do not take 5V,
    # and whose 3.3V does not reach 0.65 x 5V = 3.25V with any margin. It was
    # +5V up to REV 0.9. The circuit follows ST's reference design (AN4068,
    # Figures 4 and 5).
    # ------------------------------------------------------------------ #

    st = sch.place("gridnet_parts:ST7580", "U", "ST7580", 300, 90, ref="U4")

    # UART to ESP32
    sch.net(st, "1", "ST_TXD")
    sch.net(st, "2", "ST_RXD")
    sch.net(st, "10", "ST_RESETN")
    sch.net(st, "38", "ST_T_REQ")
    reset_r = sch.place("Device:R", "R", "10k", 270, 60, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R6")
    sch.net(reset_r, "1", "ST_RESETN")
    sch.net(reset_r, "2", "+3V3")

    # UART baud rate select: BR1=1, BR0=1 -> 57600 (Table 3 of the datasheet)
    br1_r = sch.place("Device:R", "R", "10k", 330, 60, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R7")
    sch.net(st, "39", "ST_BR1")
    sch.net(br1_r, "1", "ST_BR1")
    sch.net(br1_r, "2", "+3V3")
    br0_r = sch.place("Device:R", "R", "10k", 345, 60, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R8")
    sch.net(st, "40", "ST_BR0")
    sch.net(br0_r, "1", "ST_BR0")
    sch.net(br0_r, "2", "+3V3")

    # PL_TX_ON drives the PLC status LED directly.
    sch.net(st, "41", "PLC_LED")
    sch.no_connect(st, "37")  # PL_RX_ON -- one PLC activity signal (TX) is enough, see README.md

    # JTAG is ST's own, for the firmware in the chip's ROM. AN4068 leaves these
    # four open (they have pull-ups inside) and pulls TCK up, as below. There
    # was a header, J3, up to REV 0.9; without TDO it could not have worked.
    for p in ("4", "5", "8", "9"):
        sch.no_connect(st, p)  # TRSTN, TMS, TDO, TDI
    sch.net(st, "7", "ST_TCK")

    # "External pull-up to VDDIO required" (datasheet Table 2): TXD and TCK are
    # High-Z after reset. T_REQ and TXD also have to be high, not floating,
    # while the ESP32-C3 starts.
    for ref, net, x in (("R25", "ST_TXD", 255), ("R26", "ST_TCK", 285), ("R27", "ST_T_REQ", 315)):
        pull = sch.place("Device:R", "R", "10k", x, 40, footprint_override="Resistor_SMD:R_0603_1608Metric", ref=ref)
        sch.net(pull, "1", net)
        sch.net(pull, "2", "+3V3")

    # Reserved pins. "Pull up to VDDIO" for all but 47: AN4068 shows them to be
    # the chip's serial memory pins (SCLK, SCL, SDA, MISO, Q), some of which it
    # can drive, so each has its own resistor and none is tied to the rail.
    for i, (pin, ref) in enumerate((("31", "R32"), ("42", "R33"), ("43", "R34"), ("44", "R35"), ("48", "R36"))):
        net = f"ST_RSV{pin}"
        pull = sch.place("Device:R", "R", "10k", 365 + 10 * i, 60, footprint_override="Resistor_SMD:R_0603_1608Metric", ref=ref)
        sch.net(st, pin, net)
        sch.net(pull, "1", net)
        sch.net(pull, "2", "+3V3")
    sch.net(st, "47", "+3V3")  # "connect to VDDIO"
    for p in ("29", "30", "32"):
        sch.no_connect(st, p)  # NC

    # Power/ground scheme -- Figure 8 (supply structure) + Figure 9
    # (ground scheme) of the datasheet, reproduced exactly.
    for p in ("3", "28", "34"):
        sch.net(st, p, "+3V3")  # VDDIO x3
    for p in ("6", "14", "33", "45"):
        sch.power_pin(st, p, "GND")  # GND x4 (digital ground)

    # VSSA/VSS/exposed-pad analog-ground island, bridged to digital GND
    # through a ferrite bead (Figure 9) rather than tied directly.
    sch.net(st, "15", "ST_VSSA")
    sch.net(st, "35", "ST_VSSA")
    sch.net(st, "25", "ST_VSSA")  # VSS
    sch.net(st, "49", "ST_VSSA")  # exposed pad
    fb1 = sch.place("Device:FerriteBead", "FB", "30R 3A", 340, 100, footprint_override="Inductor_SMD:L_0805_2012Metric", ref="FB1")
    sch.net(fb1, "1", "ST_VSSA")
    sch.power_pin(fb1, "2", "GND")
    # ST_VSSA is a real ground (bridged to GND above), just not via a power
    # symbol ERC recognizes on this net directly -- flagged so ERC doesn't
    # read ST7580's own analog-ground pins as "undriven".
    sch.bare_pwr_flag(350, 95, "ST_VSSA")

    # VDD / VDD_REG_1V8 -- internally generated from VDDIO, each pin is a
    # local filter tap only ("external connections between all VDD pins
    # are not required" -- datasheet Section 6). Three independent nets,
    # each with its own decoupling cap, exactly per that section.
    vdd_a_c = sch.place("Device:C", "C", "100nF", 280, 110, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C2")
    sch.net(st, "11", "ST_VDD_A")
    sch.net(vdd_a_c, "1", "ST_VDD_A")
    sch.power_pin(vdd_a_c, "2", "GND")
    vdd_b_c = sch.place("Device:C", "C", "100nF", 320, 110, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C3")
    sch.net(st, "46", "ST_VDD_B")
    sch.net(vdd_b_c, "1", "ST_VDD_B")
    sch.power_pin(vdd_b_c, "2", "GND")
    vdd_reg_c = sch.place("Device:C", "C", "100nF", 300, 115, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C4")
    sch.net(st, "27", "ST_VDD_REG_1V8")
    sch.net(vdd_reg_c, "1", "ST_VDD_REG_1V8")
    sch.power_pin(vdd_reg_c, "2", "GND")
    # ST_VDD_A/B/REG_1V8 are all fed by ST7580's own internal 1.8V LDO (from
    # VDDIO) -- "not designed to supply external circuitry... accessible
    # for filtering purposes only" (datasheet Section 6). Flagged so ERC
    # doesn't read these internally-generated rails as undriven.
    sch.bare_pwr_flag(280, 105, "ST_VDD_A")
    sch.bare_pwr_flag(320, 105, "ST_VDD_B")
    sch.bare_pwr_flag(300, 105, "ST_VDD_REG_1V8")

    # Bulk and VDDIO decoupling, value for value from AN4068 Figure 5. The two
    # internal regulators had 100nF (1.8V) and 1uF (VCCA) up to REV 0.9; ST
    # gives them 10uF each.
    for i, (ref, value, net, gnd, fp) in enumerate([
        ("C23", "100nF", "+3V3", "GND", C0603),            # VDDIO, pin 28/34
        ("C30", "100nF", "+3V3", "GND", C0603),            # VDDIO, pin 47/3
        ("C31", "10uF", "+3V3", "GND", C0805),             # VDDIO bulk
        ("C32", "10uF", "ST_VDD_REG_1V8", "GND", C0805),   # 1.8V regulator
        ("C33", "4.7uF", "ST_VDD_PLL", "ST_VSSA", C0805),
        ("C34", "100nF", "ST_VCCA", "ST_VSSA", C0603),
        ("C35", "100pF C0G", "ST_CL", "ST_VSSA", C0603),
        ("C26", "10uF 25V", "+12V", "ST_VSSA", "Capacitor_SMD:C_1206_3216Metric"),  # VCC, to VSS
    ]):
        cap = sch.place("Device:C", "C", value, 180 + 15 * i, 270, footprint_override=fp, ref=ref)
        sch.net(cap, "1", net)
        if gnd == "GND":
            sch.power_pin(cap, "2", "GND")
        else:
            sch.net(cap, "2", gnd)

    # VDD_PLL: ferrite bead from VDD (pin 11's local rail) + its own
    # decoupling cap referenced to VSSA (both per Figure 8).
    fb2 = sch.place("Device:FerriteBead", "FB", "330R 1.5A", 280, 120, footprint_override="Inductor_SMD:L_0805_2012Metric", ref="FB2")
    sch.net(fb2, "1", "ST_VDD_A")
    sch.net(st, "16", "ST_VDD_PLL")
    sch.net(fb2, "2", "ST_VDD_PLL")
    vdd_pll_c = sch.place("Device:C", "C", "100nF", 290, 125, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C5")
    sch.net(vdd_pll_c, "1", "ST_VDD_PLL")
    sch.net(vdd_pll_c, "2", "ST_VSSA")
    sch.bare_pwr_flag(290, 130, "ST_VDD_PLL")  # fed from ST_VDD_A through FB2, same reasoning

    # VCCA: local decoupling to VSSA only, no external drive (internally
    # generated from VCC, which this design doesn't supply -- see below).
    vcca_c = sch.place("Device:C", "C", "10uF", 320, 120, footprint_override="Capacitor_SMD:C_0805_2012Metric", ref="C6")
    sch.net(st, "17", "ST_VCCA")
    sch.net(vcca_c, "1", "ST_VCCA")
    sch.net(vcca_c, "2", "ST_VSSA")
    sch.bare_pwr_flag(320, 125, "ST_VCCA")  # internally generated from VCC, same reasoning

    # 8MHz crystal, XIN/XOUT -- no external load caps needed, both pins
    # have 32pF integrated on-chip (datasheet Section 7).
    xtal = sch.place("Device:Crystal", "Y", "8MHz", 300, 60, footprint_override="Crystal:Crystal_SMD_HC49-SD", ref="Y1")
    sch.net(st, "12", "ST_XIN")
    sch.net(xtal, "1", "ST_XIN")
    sch.net(st, "13", "ST_XOUT")
    sch.net(xtal, "2", "ST_XOUT")

    # VCC (8-18V) now comes from the MT3608 boost above. It powers the power
    # amplifier and generates VCCA internally. Decoupled locally at the pin --
    # to VSS, not GND. Figure 8 of the datasheet draws VCC's capacitor to VSS
    # (the power ground), and "all supply voltages must be properly filtered
    # to their respective ground". This went to GND until REV 0.7, which put
    # the PA's supply loop -- up to 1A (I(PA_OUT)MAX) -- through FB1, the
    # ferrite Figure 9 puts between VSS and GND. VSS is on ST_VSSA (Figure 9:
    # exposed pad, VSSA and VSS tied together).
    sch.net(st, "24", "+12V")
    vcc_c = sch.place("Device:C", "C", "100nF", 360, 90, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C11")
    sch.net(vcc_c, "1", "+12V")
    sch.net(vcc_c, "2", "ST_VSSA")

    # Output current limit. The ST7580 mirrors 1/CL_RATIO of the PA output
    # current through RCL to VSS and, once the resulting voltage passes
    # CL_TH, walks TX_GAIN down a step at a time until it is back under
    # (datasheet Section 5.4):
    #
    #     RCL = CL_TH * CL_RATIO / I(PA_OUT) peak     CL_TH = 2.35V, CL_RATIO = 80
    #
    # Checked against the datasheet's own Table 8: 1 A RMS FSK is 1.41 A peak
    # -> 2.35*80/1.41 = 133 ohm, exactly the tabulated value.
    #
    # This design targets a 500 mA RMS ceiling (705 mA peak in FSK) to bound
    # what the Terminal's battery has to supply: 2.35*80/0.705 = 267 -> 270R
    # (E24). It is a hardware backstop, not the operating point -- firmware
    # sets TX_GAIN lower still when running on battery. See
    # docs/plc-adapter-power.md for the energy budget behind that number.
    rcl = sch.place("Device:R", "R", "270R", 360, 140, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R14")
    sch.net(st, "23", "ST_CL")
    sch.net(rcl, "1", "ST_CL")
    sch.net(rcl, "2", "ST_VSSA")

    # ------------------------------------------------------------------ #
    # Line coupling: TX active filter, RX passive filter, and the coupling
    # to the mains. Topology is AN4068's (ST7580 design guide, DocID022923
    # Rev 2, section 7.1); the values are NOT, because that reference design
    # is a CENELEC A-band node and GRIDNET is not -- see docs/plc-coupling.md
    # for the retuning and every number below.
    #
    # In short: A-band equipment is utility-only (docs/electrical-safety.md),
    # so this design sits in B+C, 95-140 kHz. AN4068's filters are centred on
    # 80-86 kHz, which puts our whole band on their skirt. Each resonance is
    # rescaled to ~117 kHz keeping AN4068's own Q and its own ratios between
    # corner frequency and band edge. Every resistor keeps its reference
    # value; only the reactive parts move.
    # ------------------------------------------------------------------ #

    # -- Transmission active filter (AN4068 7.1.1) ----------------------- #
    # Stage 1, an R-C low pass on TX_OUT to take the first bite out of the
    # DAC's harmonics. C22 stays 1nF: AN4068 says that value was chosen as
    # the largest that does not load TX_OUT into distortion, which is a
    # property of the pin, not of the band. So the corner moves via R alone:
    # 1k * 1nF -> 159 kHz (AN4068: 1.5k, 106 kHz, 1.12x its band edge; ours
    # is 1.14x of 140 kHz).
    tx_r = sch.place("Device:R", "R", "1k", 250, 160, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R15")
    tx_c = sch.place("Device:C", "C", "1nF C0G", 265, 170, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C12")
    # The amplifier has to idle at half its supply. C25 takes TX_OUT's own DC
    # (VCCA/2 = 2.5V) away, R23/R24 put VCC/2 in its place, and C27 below makes
    # the gain 1 at DC. Without the three, as up to REV 0.9, PA_OUT would sit at
    # 2.5V x 4.3 = 10.8V of its 12V and clip nearly every positive half wave.
    tx_cin = sch.place("Device:C", "C", "100nF", 60, 300, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C25")
    bias_t = sch.place("Device:R", "R", "47k", 85, 300, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R23")
    bias_b = sch.place("Device:R", "R", "47k", 110, 300, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R24")
    sch.net(st, "20", "ST_TX_OUT")
    sch.net(tx_cin, "1", "ST_TX_OUT")
    sch.net(tx_cin, "2", "ST_TX_BIAS")
    sch.net(bias_t, "1", "+12V")
    sch.net(bias_t, "2", "ST_TX_BIAS")
    sch.net(bias_b, "1", "ST_TX_BIAS")
    sch.net(bias_b, "2", "ST_VSSA")
    sch.net(tx_r, "1", "ST_TX_BIAS")
    sch.net(tx_r, "2", "ST_TX_FILT")
    sch.net(tx_c, "1", "ST_TX_FILT")
    sch.net(tx_c, "2", "ST_VSSA")

    # Stage 2-3, a Sallen-Key 2-pole cell built around the ST7580's own power
    # amplifier -- the datasheet exposes PA_IN+/PA_IN-/PA_OUT precisely so
    # the filter can be wrapped around it (section 5.3).
    #
    #   fC = 1 / (2*pi*sqrt(R16*R17*C13*C14)) = 221 kHz
    #   Q  = sqrt(R16*R17*C13*C14) / (R17*C14 + R16*C14 + R16*C13*(1-A0)) = 1.03
    #   A0 = 1 + R18/R19 = 1 + 33k/10k = 4.3 = 12.7 dB
    #
    # Both AN4068 formulas reproduce its own stated 150 kHz / Q=1.03 / 4.3
    # with its own values, which is what makes them safe to rescale. Q and
    # gain are invariant under scaling both caps together, so only the caps
    # change: 100pF -> 68pF moves fC by sqrt(2.15) to 221 kHz, holding
    # AN4068's 1.58x ratio between corner and band edge (150/95 = 221/140).
    sk_r1 = sch.place("Device:R", "R", "5.1k", 250, 180, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R16")
    sk_r2 = sch.place("Device:R", "R", "22k", 280, 180, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R17")
    sk_cfb = sch.place("Device:C", "C", "68pF C0G", 265, 190, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C13")
    sk_cgnd = sch.place("Device:C", "C", "68pF C0G", 295, 190, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C14")
    gain_rfb = sch.place("Device:R", "R", "33k", 320, 175, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R18")
    gain_rgnd = sch.place("Device:R", "R", "10k", 320, 190, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R19")

    sch.net(sk_r1, "1", "ST_TX_FILT")
    sch.net(sk_r1, "2", "ST_PA_SK")     # R16/R17 junction, the feedback node
    sch.net(sk_cfb, "1", "ST_PA_SK")
    sch.net(sk_cfb, "2", "ST_PA_OUT")   # feedback capacitor, around the PA
    sch.net(sk_r2, "1", "ST_PA_SK")
    sch.net(sk_r2, "2", "ST_PA_IN_P")
    sch.net(sk_cgnd, "1", "ST_PA_IN_P")
    sch.net(sk_cgnd, "2", "ST_VSSA")
    sch.net(st, "21", "ST_PA_IN_P")     # PA_IN+
    sch.net(st, "22", "ST_PA_IN_N")     # PA_IN-
    sch.net(st, "26", "ST_PA_OUT")
    sch.net(gain_rfb, "1", "ST_PA_OUT")
    sch.net(gain_rfb, "2", "ST_PA_IN_N")
    sch.net(gain_rgnd, "1", "ST_PA_IN_N")
    sch.net(gain_rgnd, "2", "ST_PA_GAIN")
    # C28 and C29 are AN4068's C16 and C9. They keep the loop stable against
    # the 10pF at PA_IN-: 7.7k with 10pF is a pole at 2MHz inside a 100MHz
    # amplifier's loop.
    for ref, value, x, a, b in (("C27", "100nF", 260, "ST_PA_GAIN", "ST_VSSA"),
                                ("C28", "27pF C0G", 285, "ST_PA_IN_N", "ST_PA_GAIN"),
                                ("C29", "4.7pF C0G", 310, "ST_PA_OUT", "ST_PA_IN_N")):
        cap = sch.place("Device:C", "C", value, x, 300, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref=ref)
        sch.net(cap, "1", a)
        sch.net(cap, "2", b)

    # -- Line coupling (AN4068 7.1.3) ------------------------------------ #
    # C16 blocks DC out of the transformer primary; T1 is the isolation
    # barrier; L3 and C17 form a series resonance into the mains, and C17 is
    # also the X1 safety capacitor standing between this board's analog
    # ground and the live conductor.
    #
    #   fc' = 1 / (2*pi*sqrt((L3 + T1 leakage) * C17))
    #       = 1 / (2*pi*sqrt(13uH * 150nF)) = 114 kHz
    #   Q into a 5 ohm line = 2*pi*fc'*L3'/5 = 1.9  ->  -3 dB over ~61 kHz
    #
    # AN4068 got Q=2 / 40 kHz here for a band 86 kHz wide, so it never asked
    # this resonance to be flat across the band. Ours is wider than the band
    # it has to carry (45 kHz), which is the easier case.
    dc_block = sch.place(
        "Device:C", "C", "10uF/50V X5R", 350, 165,
        footprint_override="Capacitor_SMD:C_1210_3225Metric", ref="C16",
    )
    coupling_t = sch.place("gridnet_parts:PLC_COUPLING_TRANSFORMER", "T", "750510231", 380, 175, ref="T1")
    line_l = sch.place(
        "Device:L", "L", "12uH", 410, 165,
        footprint_override="Inductor_SMD:L_7.3x7.3_H4.5", ref="L3",
    )
    line_c = sch.place(
        "Device:C", "C", "150nF X1", 435, 165,
        footprint_override="Capacitor_THT:C_Rect_L18.0mm_W8.0mm_P15.00mm_FKS3_FKP3", ref="C17",
    )
    sch.net(dc_block, "1", "ST_PA_OUT")
    sch.net(dc_block, "2", "PLC_COUPLING")
    sch.net(coupling_t, "1", "PLC_COUPLING")   # primary 1-4
    sch.net(coupling_t, "4", "ST_VSSA")
    sch.net(coupling_t, "10", "PLC_LINE")      # secondary 10-7
    sch.net(line_l, "1", "PLC_LINE")
    sch.net(line_l, "2", "PLC_LINE_X1")
    sch.net(line_c, "1", "PLC_LINE_X1")
    sch.net(line_c, "2", "AC_L")
    sch.net(coupling_t, "7", "AC_N")

    # Surge protection of this path, as AN4068 section 8.3 asks for and its
    # Figure 6 draws it. D1 is behind C17, where only the signal and a few
    # millivolts of 50 Hz are, so 12.8 V standoff is enough. It clamps what a
    # surge pushes through C17; D9 and D10 take what still gets through T1 to
    # the supply rails. RV1 alone does not protect the modem.
    #
    # D1 was a P6KE250CA from L to N up to REV 0.9. That part begins to conduct
    # at 237 V and the mains peak is 325 V: it would have burned at once.
    tvs = sch.place("Device:D_TVS", "D", "P6KE15CA", 185, 300, footprint_override="Diode_THT:D_5W_P10.16mm_Horizontal", ref="D1")
    sch.net(tvs, "1", "PLC_LINE_X1")
    sch.net(tvs, "2", "AC_N")
    clamp_hi = sch.place("Device:D_Schottky", "D", "STPS1L30A", 210, 300, footprint_override="Diode_SMD:D_SMA", ref="D9")
    clamp_lo = sch.place("Device:D_Schottky", "D", "STPS1L30A", 235, 300, footprint_override="Diode_SMD:D_SMA", ref="D10")
    sch.net(clamp_hi, "1", "+12V")
    sch.net(clamp_hi, "2", "ST_PA_OUT")
    sch.net(clamp_lo, "1", "ST_PA_OUT")
    sch.net(clamp_lo, "2", "ST_VSSA")

    # -- Reception passive filter (AN4068 7.1.2) ------------------------- #
    # A series resistor into a parallel L-C to analog ground: high impedance
    # at resonance, so it passes the band and shunts everything else.
    #
    #   fc = 1 / (2*pi*sqrt(L2*C15)) = 118.6 kHz
    #   Q  = w*R20*L2*C15 / (R20*RL*C15 + L2) = 1.31   (RL ~ 2 ohm, the
    #        inductor's own DC resistance -- AN4068 is explicit that RL, not
    #        just R20, sets the selectivity)
    #   -> -3 dB bandwidth ~90 kHz, so 95-140 kHz sits inside it with margin.
    #
    # R20 keeps AN4068's 150R: solving Q and fc together for the new centre
    # lands on 150R with a 12nF/150uH pair, which is the E-series-friendly
    # solution and one fewer part to justify.
    #
    # C24 (AN4068's C6) keeps RX_IN's own bias, VCCA/2, off the inductor.
    # D11 clamps the tank. Behind R20 a surge is some 0.2 A, so a small part
    # does it, and its 35pF does not move the resonance; AN4068's SM6T6V8CA
    # has about 3nF, a quarter of C15.
    rx_r = sch.place("Device:R", "R", "150R", 350, 195, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R20")
    rx_l = sch.place("Device:L", "L", "150uH", 370, 205, footprint_override="Inductor_SMD:L_1210_3225Metric", ref="L2")
    rx_c = sch.place("Device:C", "C", "12nF", 390, 205, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C15")
    sch.net(rx_r, "1", "PLC_COUPLING")
    rx_cs = sch.place("Device:C", "C", "10nF", 135, 300, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C24")
    rx_d = sch.place("Device:D_TVS", "D", "PESD5V0S1BA", 160, 300, footprint_override="Diode_SMD:D_SOD-323", ref="D11")
    sch.net(rx_r, "2", "PLC_RX")
    sch.net(rx_cs, "1", "PLC_RX")
    sch.net(rx_cs, "2", "ST_RX_IN")
    sch.net(st, "19", "ST_RX_IN")
    sch.net(rx_d, "1", "PLC_RX")
    sch.net(rx_d, "2", "ST_VSSA")
    sch.net(rx_l, "1", "PLC_RX")
    sch.net(rx_l, "2", "ST_VSSA")
    sch.net(rx_c, "1", "PLC_RX")
    sch.net(rx_c, "2", "ST_VSSA")

    # -- Deliberately not built -------------------------------------------#
    # ZC_IN, the mains zero-crossing input. AN4068 7.1.4 has a full isolated
    # circuit for it (four 56k 2512 resistors, an LL4148, a TLP781) and
    # docs/plc-coupling.md records it, but nothing in this project asks for
    # it: the datasheet calls zero-crossing detection optional (section 5.6),
    # docs/protocol.md defines no mains-synchronous behaviour, and the one
    # scenario this product exists for is the one where there is no mains to
    # synchronise to. Five parts and a second mains-referenced creepage path
    # for a feature no specification requires. Cheap to add later if the PHY
    # turns out to want it -- it is a self-contained block.
    #
    # CL_SEL would switch RCL between FSK and PSK, whose crest factors
    # differ. Not used here -- one fixed resistor means the effective RMS
    # ceiling differs slightly between modulations, acceptable for a
    # backstop. It is a digital output, so leaving it open is safe.
    sch.net(st, "18", "ST_VSSA")  # ZC_IN: "if not used connect to VSSA"
    sch.no_connect(st, "36")      # CL_SEL

    return sch


if __name__ == "__main__":
    s = build()
    xml = s.render()
    out_path = f"../{PROJECT}.kicad_sch"
    with open(out_path, "w", encoding="utf-8") as f:
        f.write(xml)
    print(f"wrote {out_path}")
