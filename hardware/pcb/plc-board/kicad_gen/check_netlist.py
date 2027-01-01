"""What the exported netlist must say, whatever the schematic script draws.

KiCad's electrical rules know pin types, not circuits: seven reversed diodes, a
surge clamp straight across the mains and a power amplifier without a bias all
passed them, up to REV 0.9. Each line here is one of those mistakes, written so
that it cannot come back. Run by route.sh:  python3 check_netlist.py FILE
"""

from __future__ import annotations

import sys

from build_pcb import parse_netlist

MAINS = {"/AC_L_IN", "/AC_L", "/AC_N", "/AC_L_F", "/AC_N_F"}

# ref -> (net of pin 1, net of pin 2). A diode's pin 1 is its cathode.
TWO_PIN = {
    "F1": ("/AC_L_IN", "/AC_L"),
    "RV1": ("/AC_L", "/AC_N"),
    "D1": ("/PLC_LINE_X1", "/AC_N"),
    "C17": ("/PLC_LINE_X1", "/AC_L"),
    "R22": ("/AC_L", "/AC_N"),
    "R9": ("/AC_L", "/AC_N"),
    "C36": ("/AC_L_F", "/AC_N_F"),   # behind L4, or it swallows the signal
    # What holds the voltages if a regulator or a resistor of one fails.
    "D13": ("/PSU_5V", "GND"),
    "D12": ("/+12V", "/OVP_Z"),
    "R31": ("/OVP_Z", "/OVP_B"),
    "R37": ("/OVP_B", "GND"),
    "R10": ("+5V", "/BOOST_EN"),
    "R29": ("/PSU_5V", "/MAINS_OK"),
    "R30": ("/MAINS_OK", "GND"),
    "R38": ("/SUPERCAP", "/C7_REF"),
    "R39": ("/C7_REF", "GND"),
    "D2": ("/PWR_LED_R", "+5V"),
    "D3": ("/PLC_LED_R", "/PLC_LED"),
    "D4": ("/WIFI_LED_CTRL", "+5V"),
    "D5": ("+5V", "/PSU_5V"),
    "D6": ("+5V", "/BENCH_5V"),
    "D7": ("+5V", "/SUPERCAP"),
    "D8": ("/+12V", "/BOOST_SW"),
    "D9": ("/+12V", "/ST_PA_OUT"),
    "D10": ("/ST_PA_OUT", "/ST_VSSA"),
    "C7": ("/SUPERCAP", "GND"),
    # The amplifier idles at VCC/2: no DC from TX_OUT, gain 1 at DC.
    "C25": ("/ST_TX_OUT", "/ST_TX_BIAS"),
    "R23": ("/+12V", "/ST_TX_BIAS"),
    "R24": ("/ST_TX_BIAS", "/ST_VSSA"),
    "C27": ("/ST_PA_GAIN", "/ST_VSSA"),
    "C24": ("/PLC_RX", "/ST_RX_IN"),
}
PINS = {
    **{("U4", pin): "/+3V3" for pin in ("3", "28", "34", "47")},   # VDDIO: the ESP32-C3's level
    ("U4", "18"): "/ST_VSSA",                                      # ZC_IN, unused
    ("U4", "24"): "/+12V",
    **{("Q1", n): net for n, net in (("1", "/OVP_B"), ("2", "GND"), ("3", "/BOOST_EN"))},
    ("U5", "4"): "/BOOST_EN",
    # One winding in each wire, both from the line to the supply: the other way
    # round the core is magnetised by the 50 Hz current and the choke is none.
    **{("L4", n): net for n, net in (("4", "/AC_L"), ("1", "/AC_L_F"), ("3", "/AC_N"), ("2", "/AC_N_F"))},
    ("U1", "1"): "/AC_L_F",
    ("U1", "2"): "/AC_N_F",
    **{("U6", n): net for n, net in (("1", "/SUPERCAP"), ("2", "/C7_REF"), ("3", "GND"))},
}
# "External pull-up required", or a pin the chip may drive itself.
PULLED_UP = ("/ST_TXD", "/ST_TCK", "/ST_T_REQ", "/ST_RESETN", "/ST_RSV31", "/ST_RSV42",
             "/ST_RSV43", "/ST_RSV44", "/ST_RSV48", "/ESP_IO9", "/ESP_IO2", "/ESP_EN", "/WIFI_LED_GPIO")
# Everything that may touch the unfused conductor.
UNFUSED = {"J1", "F1"}
# The plug's wires, and two headers inside the case. T1 is no protection for
# people, so nothing else may lead out of it.
CONNECTORS = {"J1", "J2", "J4"}


# Together they empty C1, which must be over long before C7 is empty.
VALUES = {"R29": "330R", "R30": "470R"}


def problems(path: str) -> list[str]:
    comps, nets = parse_netlist(path)
    pin = {(ref, number): net for net, nodes in nets.items() for ref, number in nodes}
    found = []
    for ref, want in TWO_PIN.items():
        have = (pin.get((ref, "1")), pin.get((ref, "2")))
        if have != want:
            found.append(f"{ref} joins {have}, not {want}")
    for node, want in PINS.items():
        if pin.get(node) != want:
            found.append(f"{node[0]} pin {node[1]} is on {pin.get(node)}, not {want}")
    for ref, want in VALUES.items():
        if comps[ref].value != want:
            found.append(f"{ref} is {comps[ref].value}, not {want}")
    for net in PULLED_UP:
        if not any(ref.startswith("R") and pin.get((ref, "2")) == "/+3V3" for ref, _n in nets.get(net, [])):
            found.append(f"{net} has no pull-up to +3V3")
    if {ref for ref, _n in nets.get("/AC_L_IN", [])} != UNFUSED:
        found.append("something besides J1 and F1 is ahead of the fuse")
    for ref in {ref for net in MAINS for ref, _n in nets.get(net, []) if ref.startswith("D")}:
        if {pin.get((ref, "1")), pin.get((ref, "2"))} <= MAINS:
            found.append(f"{ref} is directly across the mains")
    if {ref for ref in comps if ref.startswith("J")} != CONNECTORS:
        found.append(f"the connectors are not {sorted(CONNECTORS)}")
    if not comps["RV1"].value.startswith("TMOV"):
        found.append("RV1 has no thermal cutoff")
    return found


if __name__ == "__main__":
    bad = problems(sys.argv[1])
    print("\n".join(bad) if bad else "netlist: as intended")
    sys.exit(1 if bad else 0)
