"""Build hardware/pcb/main-board/main-board.kicad_sch -- the Main Board
schematic, wired per the net plan in this directory's README.md.

Layout (left to right across an A3 sheet): power tree, MCU + clock/reset,
memory + RTC + microSD, wireless module, then a column of off-board
connectors (display, keyboard, speaker, JTAG, battery).
"""

from __future__ import annotations

import schematic
from schematic import Schematic

PROJECT = "main-board"


def build() -> Schematic:
    lib_text = open("../gridnet_parts.kicad_sym", encoding="utf-8").read()
    sch = Schematic("GRIDNET Main Board", lib_text, project_name=PROJECT)

    # ------------------------------------------------------------------ #
    # Power tree: USB-C and battery -> MCP73871 charger and power path -> TPS61023 boost
    # -> two 3.3V rails (MCU/logic, RF)
    # ------------------------------------------------------------------ #

    usb = sch.place(
        "Connector:USB_C_Receptacle_USB2.0_14P", "J", "USB-C",
        30, 40, footprint_override="Connector_USB:USB_C_Receptacle_HRO_TYPE-C-31-M-12",
        ref="J1",
    )
    sch.pwr_flag(usb, "A4", "VBUS")  # externally-sourced net (whatever's on the other end of the cable)
    sch.bare_pwr_flag(15, 40, "GND")  # GND has no power_out-type pin anywhere in this design; see README.md
    sch.power_pin(usb, "B4", "VBUS")
    sch.power_pin(usb, "A9", "VBUS")
    sch.power_pin(usb, "B9", "VBUS")
    sch.power_pin(usb, "A1", "GND")
    sch.power_pin(usb, "B1", "GND")
    sch.power_pin(usb, "A12", "GND")
    sch.power_pin(usb, "B12", "GND")
    sch.power_pin(usb, "S1", "GND")
    # D+/D- routed to the ESP32-C3 module's native USB (IO18/IO19) for the
    # DFU-over-USB path described in docs/firmware-arch.md -- an assumption,
    # see README.md. Both A- and B-side pins tied together (standard for a
    # USB2.0-only, non-SuperSpeed design): the connector is reversible, so
    # whichever orientation gets plugged in, D+/D- still land on the same net.
    sch.net(usb, "A6", "USB_DP")
    sch.net(usb, "B6", "USB_DP")
    sch.net(usb, "A7", "USB_DN")
    sch.net(usb, "B7", "USB_DN")
    # CC1/CC2: fixed 5.1k to GND each, the standard "this is a UFP sink"
    # strapping so a USB-C charger/host offers 5V.
    cc1 = sch.place("Device:R", "R", "5.1k", 30, 95, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R1")
    sch.net(usb, "A5", "CC1")
    sch.net(cc1, "1", "CC1")
    sch.power_pin(cc1, "2", "GND")
    cc2 = sch.place("Device:R", "R", "5.1k", 50, 95, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R2")
    sch.net(usb, "B5", "CC2")
    sch.net(cc2, "1", "CC2")
    sch.power_pin(cc2, "2", "GND")

    # The charger also decides what the Terminal runs on: with a cable in, OUT comes from
    # the cable and the cell gets what is left over; without one, OUT comes from the cell.
    # The older arrangement hung the Terminal on the cell itself, so that its current was
    # taken out of the charging current.
    charger = sch.place("gridnet_parts:MCP73871", "U", "MCP73871-2CC", 70, 45, ref="U1")
    for pin in ("18", "19"):  # IN
        sch.power_pin(charger, pin, "VBUS")
    for pin in ("10", "11", "21"):
        sch.power_pin(charger, pin, "GND")
    for pin in ("1", "20"):
        sch.net(charger, pin, "VSYS")
    for pin in ("14", "15", "16"):  # 16 only measures
        sch.net(charger, pin, "VBATT")
    # SEL high: up to 1.65A from the cable. PROG2 counts only with SEL low (it is then the
    # 500mA limit). CE high: charge. TE high: no time limit, because the longest one there
    # is, 6 or 8 hours, is shorter than one charge of this cell; the end is at R14's current.
    for pin in ("3", "4", "9", "17"):
        sch.power_pin(charger, pin, "VBUS")
    sch.net(charger, "2", "CHG_VPCC")
    sch.net(charger, "5", "CHG_THERM")
    sch.net(charger, "12", "CHG_PROG3")
    sch.net(charger, "13", "CHG_PROG1")
    prog_r = sch.place("Device:R", "R", "1k", 100, 35, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R3")
    sch.net(prog_r, "1", "CHG_PROG1")  # 1000V / 1k = 1A, what the cell's maker recommends
    sch.power_pin(prog_r, "2", "GND")
    chg_led = sch.place("Device:LED", "D", "LED (amber)", 90, 45, footprint_override="LED_SMD:LED_0603_1608Metric", ref="D1")
    chg_led_r = sch.place("Device:R", "R", "1k", 90, 55, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R4")
    # The chip pulls STAT1 low while it charges and STAT2 low when the cell is full, so
    # the lights' cathodes go there. Both alight: a fault.
    sch.net(charger, "8", "CHG_STAT")
    sch.net(chg_led, "1", "CHG_STAT")
    sch.net(chg_led, "2", "CHG_LED_R")
    sch.net(chg_led_r, "2", "CHG_LED_R")
    sch.power_pin(chg_led_r, "1", "VBUS")
    full_led = sch.place("Device:LED", "D", "LED (green)", 110, 105, footprint_override="LED_SMD:LED_0603_1608Metric", ref="D2")
    full_led_r = sch.place("Device:R", "R", "1k", 110, 115, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R5")
    sch.net(charger, "7", "CHG_FULL")
    sch.net(full_led, "1", "CHG_FULL")
    sch.net(full_led, "2", "FULL_LED_R")
    sch.net(full_led_r, "2", "FULL_LED_R")
    sch.power_pin(full_led_r, "1", "VBUS")

    battery = sch.place(
        "Connector_Generic:Conn_01x02", "J", "BATTERY_1S", 30, 90,
        footprint_override="Connector_JST:JST_PH_B2B-PH-K_1x02_P2.00mm_Vertical",
        ref="J2",
    )
    sch.net(battery, "1", "VBATT")  # driven by U1, VBAT (power_out) -- no flag needed
    sch.power_pin(battery, "2", "GND")

    # The boost to 5V. It never switches itself off, unlike the power-bank chip that was
    # here (see README.md): with the screen dark the Terminal takes too little for such a
    # chip to believe that it is still there.
    boost = sch.place("gridnet_parts:TPS61023", "U", "TPS61023", 70, 90, ref="U2")
    boost_l = sch.place("Device:L", "L", "1uH", 55, 100, footprint_override="Inductor_SMD:L_6.3x6.3_H3", ref="L1")
    sch.net(boost, "3", "VSYS")
    sch.net(boost, "5", "BOOST_SW")
    sch.net(boost_l, "1", "BOOST_SW")
    sch.net(boost_l, "2", "VSYS")
    sch.power_pin(boost, "4", "GND")
    sch.power_pin(boost, "6", "+5V")
    sch.net(boost, "1", "BOOST_FB")  # 0.595V x (1 + R28 / R29) = 5.06V
    sch.net(boost, "2", "BOOST_EN")
    vout_c = sch.place("Device:C", "C", "22uF", 80, 105, footprint_override="Capacitor_SMD:C_0805_2012Metric", ref="C5")
    sch.power_pin(vout_c, "1", "+5V")
    sch.power_pin(vout_c, "2", "GND")
    ff_c = sch.place("Device:C", "C", "220pF", 45, 105, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C4")
    sch.power_pin(ff_c, "1", "+5V")
    sch.net(ff_c, "2", "BOOST_FB")
    # On: SW1 lifts BOOST_EN through D3, and once there are 5V, R30 and R31 hold it by
    # themselves. No processor is needed for that, so a crash, a reset or an empty chip
    # does not switch the Terminal off. Off: the MCU sees the key (PWR_KEY) held down and
    # pulls BOOST_EN low (PWR_OFF) through R34.
    key_sw = sch.place("Switch:SW_Push", "SW", "PWR_KEY", 90, 90, footprint_override="Button_Switch_THT:SW_Tactile_SPST_Angled_PTS645Vx39-2LFS", ref="SW1")
    sch.net(key_sw, "1", "PWR_KEY_SW")
    sch.net(key_sw, "2", "PWR_KEY_ON")
    key_d = sch.place("Device:D", "D", "1N4148W", 90, 75, footprint_override="Diode_SMD:D_SOD-123", ref="D3")
    sch.net(key_d, "2", "PWR_KEY_ON")
    sch.net(key_d, "1", "BOOST_EN")

    ldo_mcu = sch.place("gridnet_parts:LDL1117S33", "U", "LDL1117S33", 120, 55, ref="U3")
    sch.power_pin(ldo_mcu, "3", "+5V")
    sch.power_pin(ldo_mcu, "1", "GND")
    sch.net(ldo_mcu, "2", "+3V3_MCU")

    ldo_rf = sch.place("gridnet_parts:LDL1117S33", "U", "LDL1117S33", 120, 90, ref="U4")
    sch.power_pin(ldo_rf, "3", "+5V")
    sch.power_pin(ldo_rf, "1", "GND")
    sch.net(ldo_rf, "2", "+3V3_RF")

    # ------------------------------------------------------------------ #
    # MCU: crystal, reset, boot straps, JTAG header
    # ------------------------------------------------------------------ #

    mcu = sch.place("gridnet_parts:GD32VF103CBT6", "U", "GD32VF103CBT6", 190, 90, ref="U5")
    sch.net(mcu, "24", "+3V3_MCU")
    sch.net(mcu, "36", "+3V3_MCU")
    sch.net(mcu, "48", "+3V3_MCU")
    sch.net(mcu, "9", "+3V3_MCU")  # VDDA
    sch.power_pin(mcu, "23", "GND")
    sch.power_pin(mcu, "35", "GND")
    sch.power_pin(mcu, "47", "GND")
    sch.power_pin(mcu, "8", "GND")  # VSSA
    sch.net(mcu, "1", "+3V3_MCU")  # VBAT -- no separate RTC coin cell on the MCU itself; tied to main rail

    xtal = sch.place("Device:Crystal", "Y", "8MHz", 165, 115, footprint_override="Crystal:Crystal_SMD_HC49-SD", ref="Y1")
    sch.net(mcu, "5", "OSC_IN")
    sch.net(mcu, "6", "OSC_OUT")
    sch.net(xtal, "1", "OSC_IN")
    sch.net(xtal, "2", "OSC_OUT")
    xtal_c1 = sch.place("Device:C", "C", "30pF", 155, 115, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C1")
    xtal_c2 = sch.place("Device:C", "C", "30pF", 175, 115, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C2")
    sch.net(xtal_c1, "1", "OSC_IN")
    sch.power_pin(xtal_c1, "2", "GND")
    sch.net(xtal_c2, "1", "OSC_OUT")
    sch.power_pin(xtal_c2, "2", "GND")

    nrst_r = sch.place("Device:R", "R", "10k", 165, 60, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R6")
    sch.net(mcu, "7", "NRST")
    sch.net(nrst_r, "1", "NRST")
    sch.net(nrst_r, "2", "+3V3_MCU")
    nrst_sw = sch.place("Switch:SW_Push", "SW", "RESET", 175, 60, footprint_override="Button_Switch_THT:SW_PUSH_6mm_H4.3mm", ref="SW2")
    sch.net(nrst_sw, "1", "NRST")
    sch.power_pin(nrst_sw, "2", "GND")

    boot0_r = sch.place("Device:R", "R", "10k", 222, 55, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R7")
    sch.net(mcu, "44", "BOOT0")
    sch.net(boot0_r, "1", "BOOT0")
    sch.power_pin(boot0_r, "2", "GND")
    boot0_jp = sch.place(
        "Connector_Generic:Conn_01x02", "J", "BOOT0_OVERRIDE_JUMPER", 237, 55,
        footprint_override="Connector_PinHeader_2.54mm:PinHeader_1x02_P2.54mm_Vertical",
        ref="J3",
    )
    sch.net(boot0_jp, "1", "BOOT0")
    sch.net(boot0_jp, "2", "+3V3_MCU")

    boot1_r = sch.place("Device:R", "R", "10k", 222, 80, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R8")
    sch.net(mcu, "20", "BOOT1")  # PB2/BOOT1
    sch.net(boot1_r, "1", "BOOT1")
    sch.power_pin(boot1_r, "2", "GND")

    # JTAG, not SWD: the GD32VF103 is a RISC-V part and has no two-wire debug
    # port (datasheet 3.21, user manual 10.2). NJTRST is optional and has a
    # pull-up inside.
    jtag = sch.place(
        "Connector_Generic:Conn_01x07", "J", "JTAG_DEBUG", 222, 105,
        footprint_override="Connector_PinHeader_2.54mm:PinHeader_1x07_P2.54mm_Vertical",
        ref="J4",
    )
    sch.net(jtag, "1", "+3V3_MCU")
    sch.net(jtag, "2", "JTMS")
    sch.net(jtag, "3", "JTCK")
    sch.net(jtag, "4", "JTDI")
    sch.net(jtag, "5", "JTDO")
    sch.net(jtag, "6", "NRST")
    sch.power_pin(jtag, "7", "GND")
    sch.net(mcu, "34", "JTMS")  # PA13
    sch.net(mcu, "37", "JTCK")  # PA14
    sch.net(mcu, "38", "JTDI")  # PA15
    sch.net(mcu, "39", "JTDO")  # PB3

    # ------------------------------------------------------------------ #
    # Memory (SPI1: PA5=SCK, PA6=MISO, PA7=MOSI) + RTC (I2C1: PB6=SCL, PB7=SDA)
    # ------------------------------------------------------------------ #

    sch.net(mcu, "15", "SPI1_SCK")   # PA5
    sch.net(mcu, "16", "SPI1_MISO")  # PA6
    sch.net(mcu, "17", "SPI1_MOSI")  # PA7
    sch.net(mcu, "10", "FLASH_CS")   # PA0
    sch.net(mcu, "11", "SRAM_CS")    # PA1
    sch.net(mcu, "12", "SD_CS")      # PA2

    flash = sch.place("gridnet_parts:W25Q64JVSSIQ", "U", "W25Q64JVSSIQ", 260, 60, ref="U6")
    sch.net(flash, "8", "+3V3_MCU")
    sch.power_pin(flash, "4", "GND", stub=7.62)
    sch.net(flash, "1", "FLASH_CS")
    sch.net(flash, "6", "SPI1_SCK")
    sch.net(flash, "5", "SPI1_MOSI")
    sch.net(flash, "2", "SPI1_MISO")
    sch.net(flash, "3", "+3V3_MCU")  # ~WP -- tied inactive (not used)
    sch.net(flash, "7", "+3V3_MCU")  # ~HOLD -- tied inactive (not used)

    sram = sch.place("gridnet_parts:23LC1024", "U", "23LC1024", 260, 90, ref="U7")
    sch.net(sram, "8", "+3V3_MCU")
    sch.power_pin(sram, "4", "GND", stub=7.62)
    sch.net(sram, "1", "SRAM_CS")
    sch.net(sram, "6", "SPI1_SCK")
    sch.net(sram, "5", "SPI1_MOSI")
    sch.net(sram, "2", "SPI1_MISO")
    sch.net(sram, "3", "+3V3_MCU")  # ~WP
    sch.net(sram, "7", "+3V3_MCU")  # ~HOLD

    sdcard = sch.place(
        "Connector:Micro_SD_Card_Det2", "J", "MICROSD", 260, 120,
        footprint_override="Connector_Card:microSD_HC_Molex_104031-0811",
        ref="J5",
    )
    sch.net(sdcard, "4", "+3V3_MCU")
    sch.power_pin(sdcard, "6", "GND")
    # In SPI mode the card's chip select is DAT3, pin 2. Pin 1 is DAT2, unused.
    sch.net(sdcard, "2", "SD_CS")
    sch.power_pin(sdcard, "11", "GND")  # the socket's metal shell
    sch.net(sdcard, "5", "SPI1_SCK")
    sch.net(sdcard, "3", "SPI1_MOSI")
    sch.net(sdcard, "7", "SPI1_MISO")

    # Substituted for REV 0.4's DS3231SN -- same SCL/SDA/VBAT/32KHZ/INT-SQW
    # functionality, real verified KiCad library part; see README.md.
    rtc = sch.place("gridnet_parts:DS3231M", "U", "DS3231M", 300, 60, ref="U8")
    sch.net(rtc, "2", "+3V3_MCU")
    for gnd_pin in ("5", "6", "7", "8", "9", "10", "11", "12", "13"):
        sch.power_pin(rtc, gnd_pin, "GND")
    sch.net(mcu, "42", "I2C1_SCL")  # PB6
    sch.net(mcu, "43", "I2C1_SDA")  # PB7
    sch.net(rtc, "16", "I2C1_SCL")
    sch.net(rtc, "15", "I2C1_SDA")
    i2c_pu1 = sch.place("Device:R", "R", "4.7k", 300, 45, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R9")
    sch.net(i2c_pu1, "1", "I2C1_SCL")
    sch.net(i2c_pu1, "2", "+3V3_MCU")
    i2c_pu2 = sch.place("Device:R", "R", "4.7k", 310, 45, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R10")
    sch.net(i2c_pu2, "1", "I2C1_SDA")
    sch.net(i2c_pu2, "2", "+3V3_MCU")

    rtc_batt = sch.place(
        "Connector_Generic:Conn_01x02", "J", "CR2032_HOLDER", 300, 90,
        footprint_override="Battery:BatteryHolder_MYOUNG_BS-07-A1BJ001_CR2032",
        ref="J6",
    )
    sch.pwr_flag(rtc_batt, "1", "VBAT_RTC")  # externally-sourced net (the coin cell) -- see README.md
    sch.power_pin(rtc_batt, "2", "GND")
    sch.net(rtc, "14", "VBAT_RTC")

    # ------------------------------------------------------------------ #
    # Wireless: ESP32-C3-MINI-1U (USART1: PA9=TX, PA10=RX)
    #
    # No antenna connector, no RF net and no RF trace on this board -- see
    # README.md's "The antenna path never touched the board". The -1U's radio
    # leaves the module through the antenna jack mounted on the module itself
    # (datasheet v2.2 Table 3-1: pins 1, 2, 11, 14 and 36-53 are all GND;
    # there is no ANT or RF pad anywhere in the pin list), so the antenna is a
    # cable assembly from that jack to a bulkhead connector in the case, not
    # copper. hardware/bom.md carries the pigtail and the antenna.
    # ------------------------------------------------------------------ #

    esp = sch.place("gridnet_parts:ESP32-C3-MINI-1U", "U", "ESP32-C3-MINI-1U", 350, 60, ref="U9")
    sch.net(esp, "3", "+3V3_RF")
    # Every real GND pad (Table 3-1: 1, 2, 11, 14, 36-53), not just 1/2 --
    # see README.md's "Real ESP32-C3-MINI-1U footprint" for why this used to
    # be half-done. Pin 49 is the thermal-pad array (9 physical pads sharing
    # this one number in the footprint, see build_library.py).
    for p in ("1", "2", "11", "14", "36", "37", "38", "39", "40", "41", "42",
              "43", "44", "45", "46", "47", "48", "49", "50", "51", "52", "53"):
        sch.power_pin(esp, p, "GND")
    en_r = sch.place("Device:R", "R", "10k", 335, 45, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R11")
    sch.net(esp, "8", "ESP_EN")
    sch.net(en_r, "1", "ESP_EN")
    sch.net(en_r, "2", "+3V3_RF")
    # EN rises 10 ms after the rail (Espressif's hardware design guidelines ask
    # for 10k and 1uF), and the MCU can pull it low to restart a module that
    # hangs. The MCU's pin is an open-drain output, so EN is never driven above
    # +3V3_RF, and it floats while the MCU itself is in reset. R15 keeps C6's
    # charge from going through the pin all at once; with R11 it leaves 0.3V on
    # EN, where the module wants less than 0.8V.
    en_c = sch.place("Device:C", "C", "1uF", 320, 45, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C6")
    sch.net(en_c, "1", "ESP_EN")
    sch.power_pin(en_c, "2", "GND")
    reset_r = sch.place("Device:R", "R", "1k", 320, 65, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R15")
    sch.net(mcu, "45", "ESP_RESET")  # PB8
    sch.net(reset_r, "1", "ESP_RESET")
    sch.net(reset_r, "2", "ESP_EN")
    boot_r = sch.place("Device:R", "R", "10k", 365, 45, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R12")
    sch.net(esp, "23", "ESP_IO9")
    sch.net(boot_r, "1", "ESP_IO9")
    sch.net(boot_r, "2", "+3V3_RF")
    # The MCU can hold IO9 low (open drain, like EN) while it restarts the
    # module: the module then starts its loader on USART1 and can be given new
    # firmware even if the old one no longer starts.
    sch.net(mcu, "46", "ESP_IO9")  # PB9

    sch.net(mcu, "30", "USART1_TX")  # PA9
    sch.net(mcu, "31", "USART1_RX")  # PA10
    sch.net(esp, "30", "USART1_TX")  # ESP U0RXD <- MCU TX
    sch.net(esp, "31", "USART1_RX")  # ESP U0TXD -> MCU RX

    sch.net(esp, "26", "USB_DN")  # IO18/USB_D-
    sch.net(esp, "27", "USB_DP")  # IO19/USB_D+

    # J7 (a second, board-mounted U.FL) and J8 (an edge-mount SMA) used to sit
    # here, wired to each other through an /ANT_RF net. Both are gone: J7
    # duplicated a connector the module already carries, and nothing could
    # have driven the trace to J8 -- see README.md.

    # ------------------------------------------------------------------ #
    # Off-board connectors: display (SPI2), keyboard controller (USART2),
    # speaker (PAM8302A), keyboard backlight
    # ------------------------------------------------------------------ #

    sch.net(mcu, "26", "SPI2_SCK")   # PB13
    sch.net(mcu, "27", "SPI2_MISO")  # PB14
    sch.net(mcu, "28", "SPI2_MOSI")  # PB15
    sch.net(mcu, "25", "DISP_CS")    # PB12
    sch.net(mcu, "19", "DISP_RESET")  # PB1
    sch.net(mcu, "2", "DISP_INT")    # PC13

    disp_conn = sch.place(
        "Connector_Generic:Conn_01x08", "J", "RA8875_DISPLAY_MODULE", 415, 45,
        footprint_override="Connector_PinHeader_2.54mm:PinHeader_1x08_P2.54mm_Vertical",
        ref="J9",
    )
    # 5V and not 3.3V: the display takes up to 450mA at 3.3V, which U3 would have to
    # turn 1W into heat for. At 5V it takes 280mA and makes its own 3.3V. Its signals
    # are 3.3V in both cases. See README.md, "The display".
    sch.power_pin(disp_conn, "1", "+5V")
    sch.power_pin(disp_conn, "2", "GND")
    sch.net(disp_conn, "3", "SPI2_SCK")
    sch.net(disp_conn, "4", "SPI2_MISO")
    sch.net(disp_conn, "5", "SPI2_MOSI")
    sch.net(disp_conn, "6", "DISP_CS")
    sch.net(disp_conn, "7", "DISP_RESET")
    sch.net(disp_conn, "8", "DISP_INT")

    sch.net(mcu, "21", "USART2_TX")  # PB10
    sch.net(mcu, "22", "USART2_RX")  # PB11
    kbd_conn = sch.place(
        "Connector_Generic:Conn_01x04", "J", "KEYBOARD", 415, 75,
        footprint_override="Connector_PinHeader_2.54mm:PinHeader_1x04_P2.54mm_Vertical",
        ref="J10",
    )
    sch.net(kbd_conn, "1", "+3V3_MCU")
    sch.power_pin(kbd_conn, "2", "GND")
    sch.net(kbd_conn, "3", "USART2_TX")
    sch.net(kbd_conn, "4", "USART2_RX")

    sch.net(mcu, "41", "KBD_BACKLIGHT_PWM")  # PB5
    # Keyboard-backlight LED-array low-side switch
    kbl_fet = sch.place("Transistor_FET:BSS138", "Q", "BSS138", 445, 90, ref="Q1")
    sch.net(kbl_fet, "1", "KBD_BACKLIGHT_PWM")  # gate
    sch.power_pin(kbl_fet, "2", "GND")  # source
    kbl_conn = sch.place(
        "Connector_Generic:Conn_01x02", "J", "KEYBOARD_BACKLIGHT_LEDS", 445, 110,
        footprint_override="Connector_PinHeader_2.54mm:PinHeader_1x02_P2.54mm_Vertical",
        ref="J11",
    )
    sch.net(kbl_conn, "1", "+3V3_MCU")
    sch.net(kbl_conn, "2", "KBL_DRAIN")
    sch.net(kbl_fet, "3", "KBL_DRAIN")  # drain

    sch.net(mcu, "29", "AUDIO_SHDN")  # PA8
    amp = sch.place(
        "gridnet_parts:PAM8302AAD", "U", "PAM8302AAD", 410, 135,
        footprint_override="Package_SO:SOIC-8_3.9x4.9mm_P1.27mm", ref="U10",
    )
    sch.power_pin(amp, "6", "+5V")
    sch.power_pin(amp, "7", "GND")
    sch.net(amp, "1", "AUDIO_SHDN")  # low switches it off
    # Both inputs sit at half the supply, so each has a capacitor, and the one that is not
    # used goes to ground through the same values: then what the supply and the ground
    # carry reaches both and cancels. R16 and R39 set the gain, 150k / (51k + 10k inside)
    # = 2.5: the MCU's full 3.3V swing gives 1W in 8 ohms. Without them it would be 15.
    in_c = sch.place("Device:C", "C", "100nF", 385, 175, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C31")
    in_r = sch.place("Device:R", "R", "51k", 400, 175, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R16")
    sch.net(in_c, "1", "AUDIO_IN")
    sch.net(in_c, "2", "AMP_IN_C")
    sch.net(in_r, "1", "AMP_IN_C")
    sch.net(in_r, "2", "AMP_IN+")
    sch.net(amp, "3", "AMP_IN+")
    ref_c = sch.place("Device:C", "C", "100nF", 385, 195, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C30")
    ref_r = sch.place("Device:R", "R", "51k", 400, 195, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R39")
    sch.net(ref_c, "1", "AMP_REF_C")
    sch.power_pin(ref_c, "2", "GND")
    sch.net(ref_r, "1", "AMP_REF_C")
    sch.net(ref_r, "2", "AMP_IN-")
    sch.net(amp, "4", "AMP_IN-")
    # 1k + C below: PWM-to-analog RC filter for the mono audio source
    audio_dac_r = sch.place("Device:R", "R", "1k", 385, 155, footprint_override="Resistor_SMD:R_0603_1608Metric", ref="R13")
    sch.net(mcu, "14", "AUDIO_PWM")  # PA4
    sch.net(audio_dac_r, "1", "AUDIO_PWM")
    sch.net(audio_dac_r, "2", "AUDIO_IN")
    audio_dac_c = sch.place("Device:C", "C", "100nF", 400, 155, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref="C3")
    sch.net(audio_dac_c, "1", "AUDIO_IN")
    sch.power_pin(audio_dac_c, "2", "GND")

    speaker_conn = sch.place(
        "Connector_Generic:Conn_01x02", "J", "SPEAKER_1W_8OHM", 445, 155,
        footprint_override="Connector_PinHeader_2.54mm:PinHeader_1x02_P2.54mm_Vertical",
        ref="J12",
    )
    # The outputs switch 250000 times a second, and the speaker hangs on some 35cm of cable.
    # From 20cm on the datasheet wants a bead and 220pF at each (figure 1), or the cable
    # radiates. Which output goes to which pin does not matter with a single speaker.
    for n, (out, bead, cap, x) in enumerate((("8", "FB1", "C38", 425), ("5", "FB2", "C39", 445))):
        fb = sch.place("Device:FerriteBead", "FB", "600R 1.3A", x, 175, footprint_override="Inductor_SMD:L_0603_1608Metric", ref=bead)
        c = sch.place("Device:C", "C", "220pF", x, 195, footprint_override="Capacitor_SMD:C_0603_1608Metric", ref=cap)
        sch.net(amp, out, f"AMP_OUT{n + 1}")
        sch.net(fb, "1", f"AMP_OUT{n + 1}")
        sch.net(fb, "2", f"SPK_{n + 1}")
        sch.net(c, "1", f"SPK_{n + 1}")
        sch.power_pin(c, "2", "GND")
        sch.net(speaker_conn, str(n + 1), f"SPK_{n + 1}")

    # ------------------------------------------------------------------ #
    # Supply capacitors. Each one belongs beside the pin named here; the
    # places are in build_pcb.py. Values are from the parts' datasheets where
    # those give one (TPS61023, MCP73871, LDL1117, PAM8302A), else the usual
    # 100nF per supply pin and 10uF per rail.
    # ------------------------------------------------------------------ #

    C0603 = "Capacitor_SMD:C_0603_1608Metric"
    C0805 = "Capacitor_SMD:C_0805_2012Metric"
    supply_caps = [
        ("C7", "22uF", "+5V", C0805),       # U2 VOUT
        ("C8", "22uF", "+5V", C0805),       # U2 VOUT
        ("C9", "22uF", "VSYS", C0805),      # U2 VIN
        ("C10", "4.7uF", "VBUS", C0603),    # U1 IN
        ("C11", "4.7uF", "VBATT", C0603),   # U1 VBAT
        ("C12", "10uF", "+5V", C0805),      # U3 input
        ("C13", "10uF", "+5V", C0805),      # U4 input
        ("C14", "22uF", "+3V3_MCU", C0805),   # U3 output
        ("C15", "22uF", "+3V3_RF", C0805),    # U4 output
        ("C16", "100nF", "+3V3_MCU", C0603),  # U5 pins 48 and 1
        ("C17", "100nF", "+3V3_MCU", C0603),  # U5 pin 9, VDDA
        ("C18", "100nF", "+3V3_MCU", C0603),  # U5 pin 24
        ("C19", "100nF", "+3V3_MCU", C0603),  # U5 pin 36
        ("C20", "4.7uF", "+3V3_MCU", C0603),  # U5
        ("C21", "10uF", "+3V3_RF", C0805),    # U9
        ("C22", "100nF", "+3V3_RF", C0603),   # U9
        ("C23", "100nF", "+3V3_MCU", C0603),  # U6
        ("C24", "100nF", "+3V3_MCU", C0603),  # U7
        ("C25", "100nF", "+3V3_MCU", C0603),  # U8
        ("C26", "10uF", "+3V3_MCU", C0805),   # J5, the card draws in bursts
        ("C28", "1uF", "+5V", C0603),         # U10 VDD
        ("C32", "22uF", "+5V", C0805),        # U10
        ("C33", "10uF", "+5V", C0805),        # J9, the display
        ("C34", "100nF", "NRST", C0603),      # U5 reset pin, against glitches
        ("C35", "100nF", "BOOST_EN", C0603),  # U2, against glitches
        ("C36", "100nF", "BATT_SENSE", C0603),  # U5 pin 13
        ("C37", "4.7uF", "VSYS", C0603),      # U1 OUT
    ]
    for i, (ref, value, net, footprint) in enumerate(supply_caps):
        cap = sch.place("Device:C", "C", value, 60 + 20 * (i % 14), 260 + 40 * (i // 14), footprint_override=footprint, ref=ref)
        if net in ("+5V", "VBUS"):
            sch.power_pin(cap, "1", net)
        else:
            sch.net(cap, "1", net)
        sch.power_pin(cap, "2", "GND")

    # ------------------------------------------------------------------ #
    # Levels that must not float while the processors start
    # ------------------------------------------------------------------ #

    R0603 = "Resistor_SMD:R_0603_1608Metric"
    pulls = [
        # Boot pins of the ESP32-C3: IO2 must be high for any start, IO8 for
        # its loader (datasheet, "Boot Configurations"). Neither has a pull-up
        # inside.
        ("R18", "10k", "ESP_IO2", "+3V3_RF"),
        ("R19", "10k", "ESP_IO8", "+3V3_RF"),
        # Nothing on the shared bus may be selected before the firmware runs.
        ("R20", "10k", "FLASH_CS", "+3V3_MCU"),
        ("R21", "10k", "SRAM_CS", "+3V3_MCU"),
        ("R22", "10k", "SD_CS", "+3V3_MCU"),
        # Off until the firmware says otherwise: keyboard light, amplifier.
        ("R23", "100k", "KBD_BACKLIGHT_PWM", "GND"),
        ("R24", "100k", "AUDIO_SHDN", "GND"),
    ]
    for i, (ref, value, net, level) in enumerate(pulls):
        pull = sch.place("Device:R", "R", value, 60 + 20 * i, 350, footprint_override=R0603, ref=ref)
        sch.net(pull, "1", net)
        if level == "GND":
            sch.power_pin(pull, "2", "GND")
        else:
            sch.net(pull, "2", level)
    sch.net(esp, "5", "ESP_IO2")
    sch.net(esp, "22", "ESP_IO8")

    # Static discharge on the USB connector goes to ground here instead of
    # into the ESP32-C3.
    esd = sch.place("Power_Protection:USBLC6-2SC6", "U", "USBLC6-2SC6", 230, 350, footprint_override="Package_TO_SOT_SMD:SOT-23-6", ref="U11")
    sch.net(esd, "1", "USB_DN")
    sch.net(esd, "6", "USB_DN")
    sch.net(esd, "3", "USB_DP")
    sch.net(esd, "4", "USB_DP")
    sch.power_pin(esd, "2", "GND")
    sch.power_pin(esd, "5", "VBUS")

    # ------------------------------------------------------------------ #
    # Resistors of the charger, the boost and the power key
    # ------------------------------------------------------------------ #

    power_rs = [
        ("R14", "5.1k", "CHG_PROG3", "GND"),   # the charge ends at 1000V / 5.1k = 196mA
        ("R17", "1k", "VSYS", "PWR_KEY_SW"),   # spares SW1 the rush into C35
        ("R25", "10k", "CHG_THERM", "GND"),    # in place of a thermistor: the pack has none
        # A cable or a charger that gives too little lets VBUS sag. Below 1.23V x 3.7 =
        # 4.55V the chip takes less for the cell instead of pulling the source down.
        ("R26", "270k", "VBUS", "CHG_VPCC"),
        ("R27", "100k", "CHG_VPCC", "GND"),
        ("R28", "750k", "+5V", "BOOST_FB"),
        ("R29", "100k", "BOOST_FB", "GND"),
        # 0.27 of the 5V: 1.37V, above the 1.2V U2 asks for. While the 5V fall, the MCU lets
        # go of PWR_OFF at some 2.2V; 0.6V no longer switch U2 on again (0.9V would).
        ("R30", "270k", "+5V", "BOOST_EN"),
        ("R31", "100k", "BOOST_EN", "GND"),
        ("R32", "10k", "PWR_KEY_ON", "GND"),
        ("R33", "10k", "PWR_KEY_ON", "PWR_KEY"),  # limits what flows into an MCU without supply
        ("R34", "10k", "BOOST_EN", "PWR_OFF"),    # the same
        ("R35", "200k", "VBATT", "BATT_SENSE"),
        ("R36", "200k", "BATT_SENSE", "GND"),
        ("R37", "200k", "VBUS", "VBUS_SENSE"),
        ("R38", "200k", "VBUS_SENSE", "GND"),
    ]
    for i, (ref, value, one, two) in enumerate(power_rs):
        part = sch.place("Device:R", "R", value, 260 + 20 * (i % 8), 350 + 25 * (i // 8), footprint_override=R0603, ref=ref)
        for pin, net in (("1", one), ("2", two)):
            if net in ("GND", "+5V", "VBUS"):
                sch.power_pin(part, pin, net)
            else:
                sch.net(part, pin, net)
    sch.net(mcu, "13", "BATT_SENSE")  # PA3, ADC channel 3
    sch.net(mcu, "18", "VBUS_SENSE")  # PB0
    sch.net(mcu, "32", "PWR_KEY")     # PA11
    sch.net(mcu, "33", "PWR_OFF")     # PA12

    # ------------------------------------------------------------------ #
    # Explicitly-unused pins -- extra MCU GPIOs and peripheral features this
    # design doesn't wire up (yet). Marked no_connect rather than left
    # dangling, so ERC's pin_not_connected check reflects "intentionally
    # unused" instead of "might be a wiring bug".
    # ------------------------------------------------------------------ #

    for p in ("3", "4", "40"):
        sch.no_connect(mcu, p)  # PC14/PC15/PB4
    for p in ("1", "8", "9", "10"):
        sch.no_connect(sdcard, p)  # DAT2, DAT1 -- not used in SPI mode; card-detect switch
    for p in ("1", "3", "4"):
        sch.no_connect(rtc, p)  # 32KHZ, ~INT/SQW, ~RST -- not used by firmware yet
    for p in ("12", "13", "6", "18", "19", "20", "21", "16"):
        sch.no_connect(esp, p)  # IO0, IO1, IO3 to IO7, IO10 -- spare GPIOs
    sch.no_connect(amp, "2")  # NC
    sch.no_connect(charger, "6")  # ~PG: its pull-up would feed VBUS; VBUS_SENSE tells the MCU

    return sch


if __name__ == "__main__":
    sch = build()
    out = "../main-board.kicad_sch"
    with open(out, "w", encoding="utf-8") as f:
        f.write(sch.render())
    print(f"wrote {out}")
