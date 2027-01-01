"""Build hardware/pcb/plc-board/plc-board.kicad_pcb -- component PLACEMENT,
the isolation barrier, ground pour and design rules. No copper routing yet.

Structurally this is the Main Board's build_pcb.py with one thing added that
board never had to think about: **half of this board is at mains potential**.
Everything here follows from that.

  x = 0                     BARRIER_X = 36                       x = 100
  |<----- mains side ------>|<-- 7.96mm -->|<--- isolated side --->|
  | J1 mains in, TVS, MOV,  |   no copper  | ST7580 + coupling     |
  | X1 cap, series inductor |  either side | filter, ESP32, power  |
  |                         |              | tree, bench header    |
  |         U1 (HLK-5M05) --+--------------+-- LEDs                |
  |         T1 (coupling) --+--------------+                       |

Only two parts cross that band, and each one crosses it *inside its own
body*, where the manufacturer -- not this project -- is responsible for the
insulation: the HLK-5M05 (AC pins one end, DC pins 33.6mm away at the other)
and the coupling transformer (primary and secondary 10.16mm apart). The
barrier's width is not a number this project picked either; it is what T1's
own land pattern leaves between its primary and secondary pads once the
2.2mm pads are subtracted from the 10.16mm pitch. Wuerth chose it for
exactly this job.

check_isolation_barrier() enforces it on every pad of every net, and the
ground pour is clipped to the isolated side so a copper fill can never quietly
bridge what the placement carefully separated.

Reads the netlist exported from plc-board.kicad_sch (ref -> footprint, and
net -> [(ref, pin), ...]) and places each footprint's pads on the right net,
so the board opens in KiCad with a full ratsnest ready for routing.

Also writes ../plc-board.kicad_pro's net_settings section (NETCLASSES below
-- KiCad 7+ keeps netclasses in the project file, not the board file), so the
rules are in place before any copper is laid.

Regenerate the netlist this script reads with:
    kicad-cli sch export netlist ../plc-board.kicad_sch --format kicadsexpr -o /tmp/plc-board.net
"""

from __future__ import annotations

import json
import math
import re
from dataclasses import dataclass
from typing import Dict, List, Tuple

import pcbnew

FOOTPRINT_DIR = "/usr/share/kicad/footprints"
# Project-local footprints not in KiCad's bundled libraries -- currently just
# the real ESP32-C3-MINI-1U, vendored from Espressif's official KiCad library
# (CC-BY-SA 4.0, same license terms as KiCad's own libraries -- see
# ../gridnet_footprints.pretty/README.md for provenance).
LOCAL_FOOTPRINT_LIBS = {"gridnet_footprints": "../gridnet_footprints.pretty"}
NETLIST_PATH = "/tmp/plc-board.net"
PROJECT_PATH = "../plc-board.kicad_pro"
BOARD_W = 100.0
BOARD_H = 92.0

# ---------------------------------------------------------------------- #
# The isolation barrier.
#
# BARRIER_X is where the board stops being a low-voltage board. It moved from
# 30 to 36 when routing proved the mains column too narrow: four mains nets
# (/AC_L, /AC_N, /PLC_LINE, /PLC_LINE_X1) at 1.0mm track and 2.5mm clearance
# need a 3.5mm pitch, so ~16.5mm of channel including margins, and the column
# had 9.7mm once the parts were in it. /AC_N failed to route twice with the
# repair router closing nothing at all -- deterministic, not unlucky. The
# isolated side gives up 6mm it was no longer short of. Nothing on
# the mains side may have copper right of MAINS_MAX, nothing on the isolated
# side may have copper left of SELV_MIN, and the band between them carries no
# copper on either layer.
#
# HALF_GAP is not a number chosen here. T1's land pattern puts its primary and
# secondary pads 10.16mm apart with 2.2mm pads, leaving 7.96mm of bare
# laminate between them; half of that is 3.98. Wuerth sized that gap for a
# transformer whose whole purpose is to sit across a mains barrier, so the
# board adopts it rather than inventing its own.
#
# For context on what the standards ask: reinforced insulation from 230V mains
# to a user-accessible SELV circuit is usually quoted around 5mm creepage and
# 3-4mm clearance (IEC 60950-1 / 62368-1, pollution degree 2, material group
# IIIa), with 8mm a widely used industry rule of thumb that includes margin.
# 7.96mm sits in that band. The exact requirement depends on pollution degree,
# material group and whether the insulation is basic or reinforced -- and this
# board keeps the distance for reinforced insulation. It does not make the low
# voltage side safe to touch: T1's own insulation is only functional, so since
# REV 1.1 the closed case protects people, and nothing leads out of it.
#
# If a higher class is ever needed, the escalation is a routed slot down the
# middle of the band, which lengthens creepage without needing more board.
# ---------------------------------------------------------------------- #
# ---------------------------------------------------------------------- #
# Stackup.
#
# Four layers, and not for signal density: this board could very nearly be
# routed on two. It is four because of what has to be *planed*.
#
# The ST7580 puts nine +5V pads on three edges of a 48-pin 0.5mm-pitch
# package. Nothing passes between adjacent pads there -- a 0.2mm track with
# 0.2mm clearance needs 0.6mm and the gap is 0.25mm -- so every pin escapes
# radially and those nine have to find each other around the outside of the
# others. Four full two-layer routing runs failed on exactly that, never on
# the same pad twice: (52.05,6.70), (59.45,11.25), (59.45,8.25), and the
# pin 3 / pin 48 pair that wraps the top-left corner. A fifth run with a
# filled +5V island on F.Cu routed cleanly and was then broken by its own
# ground pour, which chopped the island from 413mm2 to 109mm2 and stranded
# eight connections. That net wants a plane, and on two layers both are spoken
# for by ground.
#
#   L1  F.Cu    signals, all components
#   L2  In1.Cu  GND plane
#   L3  In2.Cu  +3V3 plane (modem, ESP32-C3) and +5V plane (power tree)
#   L4  B.Cu    signals
#
# The barrier goes through all four. An inner plane that crossed it would
# bridge mains to SELV inside the laminate, where no inspection would ever
# find it -- which is why add_keepout_zones() and the plane outlines below
# both take their limits from the same two constants everything else does.
COPPER_LAYERS = 4
SIGNAL_LAYERS = (pcbnew.F_Cu, pcbnew.B_Cu)
PLANES = (("GND", pcbnew.In1_Cu), ("/+3V3", pcbnew.In2_Cu), ("+5V", pcbnew.In2_Cu))
# In2.Cu is shared: +3V3 above this line, under the modem and the ESP32-C3,
# and +5V below it, under the power tree. (top, bottom) in mm, None = board edge.
PLANE_SPLIT_Y = 42.0
PLANE_SPAN = {"/+3V3": (None, PLANE_SPLIT_Y - 0.25), "+5V": (PLANE_SPLIT_Y + 0.25, None)}

BARRIER_X = 36.0
HALF_GAP = 3.98
MAINS_MAX = BARRIER_X - HALF_GAP   # 32.02 -- mains copper must end here
SELV_MIN = BARRIER_X + HALF_GAP    # 39.98 -- isolated copper may start here

# Nets that are at mains potential. Everything not listed here is on the
# isolated secondary. /PLC_LINE and /PLC_LINE_X1 are the coupling path between
# T1's secondary and the live conductor -- they carry the PLC signal, but they
# are referenced to the mains, not to this board's ground.
MAINS_NETS = ("/AC_L_IN", "/AC_L", "/AC_N", "/AC_L_F", "/AC_N_F", "/PLC_LINE", "/PLC_LINE_X1")

# The two parts allowed to have pads on both sides, because each contains the
# insulation the barrier is made of: the AC-DC module and the transformer.
BARRIER_CROSSING = ("U1", "T1")

# ---------------------------------------------------------------------- #
# Trace widths and clearances.
#
# Sizing is IPC-2221's external-layer curve at 1oz copper and a 10 deg C rise:
# 0.2mm carries 0.74A, 0.4mm 1.23A, 0.8mm 2.03A, 1.0mm 2.4A.
#
# - Mains. The current here is trivial -- the HLK-5M05 draws about 30mA at
#   230V for its 5W output, which 0.2mm would carry ten times over. 1.0mm is
#   not about current at all: it is mechanical and thermal robustness on a
#   trace that can see a surge through the MOV and the TVS, and it is the
#   width every mains reference design uses for the same reason. The 2.5mm
#   clearance is the L-to-N spacing (basic insulation between two mains
#   conductors); the much larger mains-to-isolated distance is the barrier,
#   enforced geometrically rather than by a clearance rule.
# - +12V feeds the ST7580's PA. The transmit current limit is set to 500mA rms
#   by R14, and the datasheet's I(VCC) curve puts supply current near 500mA at
#   full output, so 0.4mm (1.23A) has ample margin.
# - +5V is the board's main rail: everything downstream of the ORing diodes,
#   including the boost's input and the supercapacitor's inrush through R11.
#
# GND deliberately has no class and stays at the default -- its current is
# carried by the pour, not by traces. The two 3V3 rails carry the ESP32's
# ~350mA transmit peak, inside 0.2mm's 0.74A.
# ---------------------------------------------------------------------- #
NETCLASSES: Dict[str, Tuple[float, float, List[str]]] = {
    "Mains": (1.0, 2.5, list(MAINS_NETS)),
    "Power_12V": (0.4, 0.2, ["/+12V", "/BOOST_SW"]),
    "Power_5V": (0.4, 0.2, ["+5V", "/PSU_5V", "/BENCH_5V"]),
    # Also some 50mA of the ST7580's VDDIO since REV 1.0, and the diodes
    # leave the AMS1117 little to spare, so the drop counts.
    "Power_3V3": (0.3, 0.2, ["/+3V3"]),
    # The amplifier's current on its way back (0.7A at the peak, where R14 ends
    # it), and what the supercapacitor gives when the mains fails. /ST_PA_OUT
    # should be here too, but at 0.3mm the router does not get out of U4 with it;
    # at 0.2mm its 37mm are 0.09 ohm, next to a line of some ohms.
    "Power_signal": (0.3, 0.2, ["/PLC_COUPLING", "/ST_VSSA", "/SUPERCAP"]),
}

# Fine-pitch escape: a tighter rule, but only around these parts.
#
# U4 is a 48-pin 0.5mm-pitch QFN with power pins interleaved among its
# signals, and at 0.2mm track and 0.2mm clearance its signals cannot get out.
# Pins 4 and 5 (JTAG, routed up to REV 0.9) sit between pin 3's +5V fanout via and pin 6's GND via,
# whose copper edges are 0.9mm apart; two 0.2mm tracks need 1.0mm to pass
# (two widths, three clearances). They need 0.75mm at 0.15/0.15. Adjacent
# signals cannot fan out at 45 degrees either: 0.5mm pitch leaves 0.354mm
# between them, against 0.4mm needed at 0.2/0.2 and 0.3mm at 0.15/0.15. Every
# routing attempt at 0.2mm ended with one to four of U4's signals unrouted,
# and only ever U4's.
#
# So inside a named rule area around each part listed here, clearance drops
# to ESCAPE_CLEARANCE (a custom rule in plc-board.kicad_dru), and the nets on
# the part's signal pins route at ESCAPE_WIDTH (the "Escape" netclass, whose
# clearance stays 0.2mm everywhere else).
ESCAPE_AREAS = {"U4": 3.0}   # ref -> margin in mm beyond its courtyard
ESCAPE_WIDTH = 0.15
ESCAPE_CLEARANCE = 0.15
# Kept at the Default width: these carry the PA's current, not a signal. The
# ST7580's I(VCC)-vs-I(PA_OUT) curve runs to ~500mA, PA_OUT drives the line
# coupling, and VSSA (the exposed pad's net) is where that current returns.
ESCAPE_EXCLUDE = ("/ST_PA_OUT", "/ST_VSSA")
DRU_PATH = "../plc-board.kicad_dru"


def escape_area_name(ref: str) -> str:
    return f"{ref}_ESCAPE"


def escape_nets(board: "pcbnew.BOARD") -> List[str]:
    """Nets on ESCAPE_AREAS parts' pins that no other netclass claims."""
    claimed = {net for _w, _c, nets in NETCLASSES.values() for net in nets}
    planed = {name for name, _layer in PLANES}
    found = set()
    for ref in ESCAPE_AREAS:
        fp = board.FindFootprintByReference(ref)
        for pad in fp.Pads():
            name = pad.GetNetname()
            if name and name not in claimed and name not in planed and name not in ESCAPE_EXCLUDE:
                found.add(name)
    return sorted(found)


def add_escape_areas(board: "pcbnew.BOARD") -> int:
    """A named rule area per ESCAPE_AREAS part, forbidding nothing.

    It exists only to be named by the custom DRC rule; every other piece of
    this toolchain that reads rule areas checks what they forbid rather than
    treating any rule area as a keepout.
    """
    for ref, margin in ESCAPE_AREAS.items():
        boxes = [box for r, box in courtyard_boxes(board) if r == ref]
        if not boxes:
            raise SystemExit(f"{ref} has no courtyard -- cannot size its escape area")
        box = boxes[0]
        left, top = box.GetLeft() / 1e6 - margin, box.GetTop() / 1e6 - margin
        right, bottom = box.GetRight() / 1e6 + margin, box.GetBottom() / 1e6 + margin
        zone = pcbnew.ZONE(board)
        zone.SetIsRuleArea(True)
        zone.SetDoNotAllowTracks(False)
        zone.SetDoNotAllowVias(False)
        zone.SetDoNotAllowPads(False)
        zone.SetDoNotAllowCopperPour(False)
        zone.SetDoNotAllowFootprints(False)
        layers = pcbnew.LSET()
        for layer in ALL_COPPER:
            layers.AddLayer(layer)
        zone.SetLayerSet(layers)
        outline = zone.Outline()
        outline.NewOutline()
        for x, y in ((left, top), (right, top), (right, bottom), (left, bottom)):
            outline.Append(mm(x), mm(y))
        zone.SetZoneName(escape_area_name(ref))
        board.Add(zone)
    return len(ESCAPE_AREAS)


def write_escape_rules() -> None:
    """The custom DRC rule behind ESCAPE_AREAS."""
    rules = ["(version 1)"]
    for ref in ESCAPE_AREAS:
        rules.append(
            f'(rule "{ref} fine-pitch escape"\n'
            f'  (condition "A.intersectsArea(\'{escape_area_name(ref)}\')")\n'
            f"  (constraint clearance (min {ESCAPE_CLEARANCE}mm)))"
        )
    with open(DRU_PATH, "w", encoding="utf-8") as f:
        f.write("\n".join(rules) + "\n")
    print(f"wrote {DRU_PATH} ({len(ESCAPE_AREAS)} escape rules)")

# M3 clearance holes in the corners, not in the schematic: (ref, x, y). H1 and H2
# are among the mains tracks: a metal screw there would be 1 mm from live
# copper. H3 and H4 are in the ground plane, which T1 alone keeps apart from the
# mains. All four take plastic posts or nylon screws only.
MOUNTING_HOLES = (("H1", 3.6, 3.6), ("H2", 3.6, 88.4), ("H3", 96.4, 3.6), ("H4", 96.4, 88.4))

# Printed on the board besides the designators: (text, x, y, size in mm).
BOARD_TEXTS = (
    ("230V~", 26.8, 54.6, 1.6),
    ("DANGER", 26.8, 57.8, 1.6),
    ("F1 = T1AH 250V", 18.6, 38.4, 1.0, 90),
    ("RV1 = TMOV20RP275E", 27.0, 12.6, 1.0, 90),
    ("GRIDNET Adapter REV 1.4", 86.0, 71.5, 1.0),
    ("TX", 75.2, 21.65, 0.8),   # J2, a name beside each pin
    ("RX", 75.2, 24.19, 0.8),
    ("GND", 74.8, 26.73, 0.8),
    ("3V3", 74.8, 29.27, 0.8),
    ("IO9", 74.8, 31.81, 0.8),
    ("EN", 75.2, 34.35, 0.8),
    ("BENCH ONLY", 87.5, 75.4, 1.0),
    ("NEVER WITH 230V", 87.5, 77.6, 1.0),
    ("+5V", 82.6, 82.0, 0.8),
    ("GND", 92.4, 82.0, 0.8),
)

# Ground pour / stitching geometry
ZONE_INSET = 0.5      # mm from the board outline
STITCH_PITCH = 5.0    # mm between stitching vias, across the whole board
VIA_DIAMETER = 0.6
VIA_DRILL = 0.3


def mm(v: float) -> int:
    return pcbnew.FromMM(v)


@dataclass
class CompInfo:
    ref: str
    footprint: str
    value: str


def parse_netlist(path: str) -> Tuple[Dict[str, CompInfo], Dict[str, List[Tuple[str, str]]]]:
    text = open(path, encoding="utf-8").read()
    comps: Dict[str, CompInfo] = {}
    for ref, value, fp in re.findall(
        r'\(comp \(ref "([^"]+)"\)\s*\(value "([^"]*)"\)\s*\(footprint "([^"]*)"\)', text
    ):
        comps[ref] = CompInfo(ref=ref, footprint=fp, value=value)

    nets: Dict[str, List[Tuple[str, str]]] = {}

    # Parse each (net (code..) (name..) (node..)* ) block via our own
    # balanced-paren scanner (sexp.py, already built for the schematic
    # generator) since node lists have nested parens regex can't cleanly
    # bound.
    import sexp

    idx = text.index("(nets")
    nets_block = sexp.extract_balanced(text, idx)
    pos = 0
    while True:
        net_idx = nets_block.find("(net ", pos)
        if net_idx == -1:
            break
        net_text = sexp.extract_balanced(nets_block, net_idx)
        pos = net_idx + len(net_text)
        name_m = re.search(r'\(name "([^"]+)"\)', net_text)
        if not name_m:
            continue
        name = name_m.group(1)
        nodes = re.findall(r'\(node \(ref "([^"]+)"\) \(pin "([^"]+)"\)', net_text)
        nets.setdefault(name, []).extend(nodes)
    return comps, nets


def write_project_netclasses(extra: Dict[str, Tuple[float, float, List[str]]] = None) -> None:
    """Write NETCLASSES into ../plc-board.kicad_pro.

    KiCad 7+ stores netclasses in the project file rather than the board, and
    the Specctra DSN exporter reads them from there -- so this has to run
    before the DSN is handed to Freerouting for the widths to mean anything.
    """
    with open(PROJECT_PATH, encoding="utf-8") as f:
        project = json.load(f)

    settings = project["net_settings"]
    default = next(c for c in settings["classes"] if c["name"] == "Default")
    classes = [default]
    patterns = []
    for name, (width, clearance, nets) in {**NETCLASSES, **(extra or {})}.items():
        cls = dict(default)
        cls.update(name=name, track_width=width, clearance=clearance,
                   priority=len(classes))
        # Vias on a power net should not be a bottleneck narrower than the
        # trace feeding them; default 0.6/0.3 is fine up to ~1A, wider above.
        if width >= 0.6:
            cls.update(via_diameter=0.8, via_drill=0.4)
        classes.append(cls)
        patterns += [{"netclass": name, "pattern": net} for net in nets]

    settings["classes"] = classes
    settings["netclass_patterns"] = patterns
    with open(PROJECT_PATH, "w", encoding="utf-8") as f:
        json.dump(project, f, indent=2)
    print(f"wrote {PROJECT_PATH} ({len(classes) - 1} netclasses, {len(patterns)} net assignments)")


def add_gnd_zones(board: "pcbnew.BOARD", gnd_net: "pcbnew.NETINFO_ITEM") -> None:
    """Fill both copper layers with a GND pour -- on the isolated side only.

    This is the one place the Main Board's version could not be reused as-is.
    There, the pour is the whole board inset from the outline. Here a pour that
    ran the full width would put GND copper straight through the isolation
    barrier and out into the mains side, which is the exact thing the placement
    exists to prevent -- and it would do it silently, since a zone is not a
    track and does not show up in a routing review.

    So the pour starts at SELV_MIN and runs to the right edge. The mains side
    gets no plane at all, which is also correct on its own terms: there is no
    mains-referenced ground net on this board (no PE conductor -- the Schuko
    plug's earth pin is not used), so there is nothing for a plane over there
    to be.
    """
    left = max(SELV_MIN, ZONE_INSET)
    right = BOARD_W - ZONE_INSET
    top, bottom = ZONE_INSET, BOARD_H - ZONE_INSET
    for layer in (pcbnew.F_Cu, pcbnew.B_Cu):
        zone = pcbnew.ZONE(board)
        zone.SetLayer(layer)
        zone.SetNet(gnd_net)
        zone.SetIsFilled(False)  # see pour_ground() -- the fill is a later step
        # Solid pad connections rather than thermal reliefs: this board is
        # reflow-assembled, and solid copper buys a lower-impedance return on
        # every ground pin. Same reasoning and same trade as the Main Board.
        zone.SetPadConnection(pcbnew.ZONE_CONNECTION_FULL)
        zone.SetLocalClearance(mm(0.2))
        zone.SetMinThickness(mm(0.2))
        zone.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
        outline = zone.Outline()
        outline.NewOutline()
        for x, y in ((left, top), (right, top), (right, bottom), (left, bottom)):
            outline.Append(mm(x), mm(y))
        board.Add(zone)


ALL_COPPER = (pcbnew.F_Cu, pcbnew.In1_Cu, pcbnew.In2_Cu, pcbnew.B_Cu)


def add_plane_zones(board: "pcbnew.BOARD", nets: Dict[str, "pcbnew.NETINFO_ITEM"]) -> int:
    """Pour the two inner planes, isolated side only.

    These go in with the ground pour, AFTER routing -- which is a reversal of
    how they were first built, and the reversal is the point.

    Pouring them before the DSN export makes Freerouting treat GND and +5V as
    already connected wherever the plane reaches, so it lays no copper for
    them. That assumption is false: a pad on F.Cu is not connected to a plane
    on In2.Cu without a via, and nothing was placing those vias. Eight routing
    attempts ended one connection short, and the holdouts were not random --
    four of eight were U4's pin 3 / pin 48 pair, and the other four were its
    right-edge +5V pads. Freerouting thought it was done; DRC knew better.

    So the planes now arrive after the router has connected those nets the
    ordinary way, with four layers to do it on. The planes then reinforce what
    is already electrically correct rather than standing in for it.

    Both stop at SELV_MIN. There is no mains-referenced plane on this board
    and there is no plane crossing the barrier; the Schuko earth pin is unused,
    so the mains side has nothing a plane could be for.
    """
    left = max(SELV_MIN, ZONE_INSET)
    right = BOARD_W - ZONE_INSET
    top, bottom = ZONE_INSET, BOARD_H - ZONE_INSET
    for net_name, layer in PLANES:
        net = nets.get(net_name)
        if net is None:
            raise SystemExit(f"no {net_name} net -- cannot pour its plane")
        span_top, span_bottom = PLANE_SPAN.get(net_name, (None, None))
        y1 = top if span_top is None else span_top
        y2 = bottom if span_bottom is None else span_bottom
        zone = pcbnew.ZONE(board)
        zone.SetLayer(layer)
        zone.SetNet(net)
        zone.SetIsFilled(False)
        zone.SetPadConnection(pcbnew.ZONE_CONNECTION_FULL)
        zone.SetLocalClearance(mm(0.2))
        zone.SetMinThickness(mm(0.2))
        zone.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
        zone.SetZoneName(f"plane-{net_name}")
        outline = zone.Outline()
        outline.NewOutline()
        for x, y in ((left, y1), (right, y1), (right, y2), (left, y2)):
            outline.Append(mm(x), mm(y))
        board.Add(zone)
    return len(PLANES)


# U4's heat copper: /ST_VSSA on B.Cu, (left, top, right, bottom) in mm. AN4068
# 9.1.1 wants the area below "as large as possible" and tracks far from it. Up to
# REV 1.3 it was 29mm2, cut in three by two tracks. It also carries the
# amplifier's return: C26 and D10 stand at its lower end.
HEAT_AREA = (57.0, 5.0, 69.4, 31.5)
# The part of it that stays free of tracks. Beside it the copper takes what the
# tracks leave: U4's pins need the way out.
HEAT_KEEPOUT = ((60.3, 7.8), (68.2, 7.8), (68.2, 19.0), (66.6, 20.6), (66.6, 31.0), (60.3, 31.0))
HEAT_AREA_NAME = "U4_HEAT"


def add_keepout_zones(board: "pcbnew.BOARD") -> int:
    """Rule areas the autorouter has to respect, added at PLACEMENT time.

    Placement keeps mains copper and isolated copper apart, but placement only
    controls pads. Once the board goes to Freerouting the barrier band is just
    empty board area, and empty board area on a dense two-layer design is
    exactly where a router looks for room. Nothing in the DSN would tell it
    otherwise: KiCad's Specctra exporter turns rule areas into `keepout`
    records, so a rule area here is the only thing that does.

    A smoke test bears out that the risk is real rather than theoretical only
    in one direction: a two-pass run without this zone happened not to cross
    the band, because no *net* has pads on both sides and so no connection
    needs to. But a longer run optimising net length has every reason to cut
    through it, and "it did not happen the first time" is not a design rule.

    Two areas:

    1. The isolation barrier, both copper layers, full board height.
    2. The strip between the ESP32's antenna keepout and the right board edge.
       Espressif's own rule area stops 0.7mm short of the edge, so the ground
       pour would otherwise fill a sliver of copper directly off the end of a
       PCB antenna. Outside the manufacturer's declared keepout and therefore
       legal, but copper at a radiating edge is not something to ship because
       a datasheet did not explicitly forbid it.
    """
    specs = [
        ("barrier", [(MAINS_MAX, 0.0), (SELV_MIN, 0.0), (SELV_MIN, BOARD_H), (MAINS_MAX, BOARD_H)]),
    ]
    esp = board.FindFootprintByReference("U2")
    if esp is None:
        raise SystemExit("U2 not placed -- cannot extend its antenna keepout to the edge")
    antenna = next((z for z in esp.Zones() if z.GetIsRuleArea()), None)
    if antenna is None:
        raise SystemExit("U2's footprint has no antenna rule area -- wrong footprint variant?")
    bb = antenna.Outline().BBox()
    right = bb.GetRight() / 1e6
    if right < BOARD_W:
        top, bottom = bb.GetTop() / 1e6, bb.GetBottom() / 1e6
        specs.append(("antenna-to-edge",
                      [(right, top), (BOARD_W, top), (BOARD_W, bottom), (right, bottom)]))

    # 3. U4's heat copper on the underside: no tracks through it, vias are fine.
    specs.append((HEAT_AREA_NAME, list(HEAT_KEEPOUT)))

    for name, points in specs:
        heat = name == HEAT_AREA_NAME
        zone = pcbnew.ZONE(board)
        zone.SetIsRuleArea(True)
        zone.SetDoNotAllowTracks(True)
        zone.SetDoNotAllowVias(not heat)
        zone.SetDoNotAllowPads(not heat)
        zone.SetDoNotAllowCopperPour(not heat)
        zone.SetDoNotAllowFootprints(False)
        layers = pcbnew.LSET()
        for layer in (pcbnew.B_Cu,) if heat else ALL_COPPER:
            layers.AddLayer(layer)
        zone.SetLayerSet(layers)
        outline = zone.Outline()
        outline.NewOutline()
        for x, y in points:
            outline.Append(mm(x), mm(y))
        zone.SetZoneName(name)
        board.Add(zone)
    return len(specs)


def make_via(board: "pcbnew.BOARD", net: "pcbnew.NETINFO_ITEM", x_nm: int, y_nm: int) -> None:
    via = pcbnew.PCB_VIA(board)
    via.SetPosition(pcbnew.VECTOR2I(x_nm, y_nm))
    # SetFrontWidth, not the layer-less SetWidth: KiCad 9's padstack model wants
    # a layer, and the one-argument overload trips an assertion per via.
    via.SetFrontWidth(mm(VIA_DIAMETER))
    via.SetDrill(mm(VIA_DRILL))
    via.SetNet(net)
    via.SetLayerPair(pcbnew.F_Cu, pcbnew.B_Cu)
    # Locked: every via made here is placed on purpose -- thermal, stitching,
    # fanout -- and finish_routing.py's rip-up leaves locked copper alone.
    # Without that, ripping up /ST_VSSA as a neighbour took U4's sixteen
    # exposed-pad thermal vias with it, and re-routing the net as a pad chain
    # would never have put them back.
    via.SetLocked(True)
    board.Add(via)


# Parts whose footprint has an exposed/thermal pad that wants stitching down
# into the ground plane, and the pad number that carries it.
THERMAL_PADS = {
    "U2": "49",   # ESP32-C3-MINI-1's 3x3 thermal-pad array, per Espressif's
                  # hardware design guidelines.
    "U4": "49",   # ST7580's exposed pad. Its datasheet asks for it in as many
                  # words -- "recommended that the exposed pad be thermally
                  # connected to a copper ground plane for enhanced electrical
                  # and thermal performance" (Table 2) -- and its 50 degC/W
                  # thermal resistance is measured on a board that does it.
                  #
                  # U4 used the ..._ThermalVias footprint variant first, which
                  # carries its own 25-hole array. Two problems with it: the
                  # vias here then stacked on top of the footprint's, and the
                  # library's holes are 0.2mm, under the 0.3mm minimum in this
                  # project's board setup (and JLCPCB's standard process, which
                  # hardware/bom.md's PCB line assumes). DRC reported all 25 as
                  # drill_out_of_range. The plain footprint plus this table
                  # puts every via on the board through one function at one
                  # size.
}


# For a thermal pad that is a single exposed pad rather than an array of
# islands, how many vias to put across it. AN4068 measures the ST7580's
# 50 degC/W on "2-side PCB with thermal pad and 4x4 thermal via array", so that
# is the number, not a guess.
THERMAL_ARRAY = {"U4": 4}


def add_thermal_vias(board: "pcbnew.BOARD", gnd_net: "pcbnew.NETINFO_ITEM") -> int:
    """Stitch every exposed thermal pad down into the ground plane.

    Two shapes of thermal pad turn up on this board and they need different
    treatment:

    - The ESP32-C3-MINI-1's pad 49 is nine separate copper islands in the
      footprint, so one via per island lands in the right place by definition.
    - The ST7580's is one 5.1 x 5.1mm exposed pad. A single via at its centre
      would be a token gesture; AN4068 measures the part's thermal resistance
      with a 4x4 array, so THERMAL_ARRAY spreads that many across the pad,
      inset far enough that no via breaks the pad edge.

    These go in at PLACEMENT time, not with the rest of the stitching after
    routing, because the router has to know they are there: given the space an
    autorouter will run B.Cu traces straight under a module, and vias added
    afterwards land on top of them. Two nets got shorted that way on the Main
    Board before the ordering was fixed.
    """
    count = 0
    for ref, pad_number in THERMAL_PADS.items():
        fp = board.FindFootprintByReference(ref)
        if fp is None:
            raise SystemExit(f"{ref} not placed -- cannot add its thermal vias")
        pads = [p for p in fp.Pads() if p.GetNumber() == pad_number]
        if not pads:
            raise SystemExit(f"{ref} has no pad {pad_number} -- thermal pad missing from the footprint")
        if len(pads) > 1:
            for pad in pads:
                pos = pad.GetPosition()
                make_via(board, gnd_net, pos.x, pos.y)
                count += 1
            continue
        pad = pads[0]
        n = THERMAL_ARRAY.get(ref, 1)
        if n <= 1:
            pos = pad.GetPosition()
            make_via(board, gnd_net, pos.x, pos.y)
            count += 1
            continue
        centre = pad.GetPosition()
        # Keep the whole via annulus inside the pad, with the board's own
        # clearance to spare, then spread n of them evenly across what is left.
        inset = mm(VIA_DIAMETER / 2 + 0.2)
        span_x = pad.GetSizeX() - 2 * inset
        span_y = pad.GetSizeY() - 2 * inset
        if span_x <= 0 or span_y <= 0:
            raise SystemExit(f"{ref} pad {pad_number} is too small for a {n}x{n} via array")
        for i in range(n):
            for j in range(n):
                x = centre.x - span_x / 2 + span_x * i / (n - 1)
                y = centre.y - span_y / 2 + span_y * j / (n - 1)
                make_via(board, gnd_net, int(x), int(y))
                count += 1
    return count


# Fine-pitch parts whose power pins get a fanout stub and via at build time.
FANOUT_PARTS = ("U4",)


def add_power_fanout(board: "pcbnew.BOARD", nets: Dict[str, "pcbnew.NETINFO_ITEM"]) -> int:
    """Give every power pad on a fine-pitch part its own stub and via, outward.

    This is what a person does by hand on a 48-pin QFN and what no autorouter
    on this board would do for itself. The ST7580 has nine +5V pads spread over
    three edges; nothing passes between adjacent pads at 0.5mm pitch, so each
    one escapes radially, and the router then has to bring nine radial escapes
    back together around the outside of eleven others. Every routing run this
    project has made ended on that: with planes declared up front it was the
    top-left corner pair and the right edge, with planes deferred it was the
    right edge three times out of three, pins 28, 31 and 34 at x=59.45.

    A stub and a via turns each of those from "find your way to the other
    eight" into "go 1.6mm and drop to the plane". The vias are placed before
    the DSN export, so Freerouting sees them as copper already on the net and
    routes to whichever is convenient instead of chasing pads.
    """
    planed = {name for name, _layer in PLANES}
    clear = mm(VIA_DIAMETER / 2 + 0.25)
    obstacles = []
    for fp in board.GetFootprints():
        for pad in fp.Pads():
            obstacles.append((pad.GetBoundingBox(), pad.GetNetname()))
    # Holes already on the board, so the fanout does not drill into its own
    # neighbours. U4's power pads sit on a 0.5mm pitch; sending each one the
    # same 1.6mm outward puts their vias on that same pitch, which with a
    # 0.3mm drill is 0.2mm hole-to-hole against a 0.25mm rule. Three pairs came
    # back from DRC exactly that way once the stackup made the rule real. The
    # distance sweep below now steps a crowded neighbour further out instead.
    holes = [(v.GetPosition().x, v.GetPosition().y, v.GetDrillValue())
             for v in board.GetTracks() if isinstance(v, pcbnew.PCB_VIA)]
    hole_gap = mm(STACKUP["min_hole_to_hole_mm"])

    def hole_clear(x: int, y: int) -> bool:
        need = mm(VIA_DRILL) / 2 + hole_gap
        return all((x - hx) ** 2 + (y - hy) ** 2 >= (need + hd / 2) ** 2
                   for hx, hy, hd in holes)

    # Fanouts already placed, as (net, stub start, via centre). Checked by
    # real distance, not by the pad-obstacle boxes above: those are squares
    # 1.1mm across, so two of them demanded 1.1mm between vias that need
    # 0.8mm (two radii and a clearance), and that alone kept pin 45's GND via
    # and the 42-44 +5V via, 1.0mm apart, from both existing. The stubs are
    # checked too, which the boxes never did: a stub running past another
    # net's via is as much a clearance error as two vias touching.
    fanouts: List[Tuple[str, List[Tuple["pcbnew.VECTOR2I", "pcbnew.VECTOR2I"]], "pcbnew.VECTOR2I"]] = []
    via_gap = VIA_DIAMETER + 0.2            # via to via, centre to centre
    stub_gap = VIA_DIAMETER / 2 + 0.2 + 0.1  # via centre to a 0.2mm stub

    def seg_dist_mm(p: "pcbnew.VECTOR2I", a: "pcbnew.VECTOR2I", b: "pcbnew.VECTOR2I") -> float:
        ax, ay, bx, by, px, py = a.x / 1e6, a.y / 1e6, b.x / 1e6, b.y / 1e6, p.x / 1e6, p.y / 1e6
        ex, ey = bx - ax, by - ay
        length_sq = ex * ex + ey * ey
        t = 0.0 if length_sq == 0 else max(0.0, min(1.0, ((px - ax) * ex + (py - ay) * ey) / length_sq))
        return math.hypot(px - (ax + t * ex), py - (ay + t * ey))

    def fanout_clear(name: str, segs, via: "pcbnew.VECTOR2I") -> bool:
        """`segs` is the stub as a list of (start, end) legs ending at `via`."""
        for other, o_segs, o_via in fanouts:
            if other == name:
                continue
            if math.hypot((via.x - o_via.x) / 1e6, (via.y - o_via.y) / 1e6) < via_gap:
                return False
            if any(seg_dist_mm(o_via, a, b) < stub_gap for a, b in segs):
                return False
            if any(seg_dist_mm(via, a, b) < stub_gap for a, b in o_segs):
                return False
        return True

    def legs_clear_of_pads(name: str, segs) -> bool:
        """Each leg keeps the Default clearance from other nets' pads.

        The straight stubs never needed this -- they run out along their own
        pad's row -- but a dogleg crosses a neighbour's row, so it is checked
        against every pad by sampling along the leg.
        """
        limit = 0.1 + 0.2  # half a 0.2mm stub, plus clearance
        for a, b in segs:
            for i in range(21):
                t = i / 20
                px = (a.x + (b.x - a.x) * t) / 1e6
                py = (a.y + (b.y - a.y) * t) / 1e6
                for box, net in obstacles:
                    if net == name:
                        continue
                    dx = max(box.GetLeft() / 1e6 - px, 0, px - box.GetRight() / 1e6)
                    dy = max(box.GetTop() / 1e6 - py, 0, py - box.GetBottom() / 1e6)
                    if math.hypot(dx, dy) < limit:
                        return False
        return True

    def add_track(net_name: str, a: "pcbnew.VECTOR2I", b: "pcbnew.VECTOR2I") -> None:
        track = pcbnew.PCB_TRACK(board)
        track.SetStart(a)
        track.SetEnd(b)
        track.SetWidth(mm(0.2))
        track.SetLayer(pcbnew.F_Cu)
        track.SetNet(nets[net_name])
        track.SetLocked(True)  # part of the fanout, like its via
        board.Add(track)

    placed = 0
    for ref in FANOUT_PARTS:
        fp = board.FindFootprintByReference(ref)
        if fp is None:
            raise SystemExit(f"{ref} not placed -- cannot fan out its power pins")
        centre = fp.GetPosition()

        # Group pads by package edge, then into runs of adjacent pads on the
        # same net. One via per run, not one per pad.
        #
        # One per pad built a wall. A via 1.6mm out on a pad's own row blocks
        # both neighbouring rows for 1.2mm (via radius, clearance, half a
        # track), and on U4's right edge the power pads interleave with
        # signals: 48 47 +5V, 46 VDD_B, 45 GND, 44 43 42 +5V, 41 PLC_LED,
        # 40 BR0, 39 BR1. Every signal there had a fanout via across its only
        # way out, and every REV 0.6 run ended on one of them -- pins 39, 40,
        # 41 and 46, with the top and bottom edges' 4, 9, 23 and 27 not far
        # behind. A run of same-net pads bridged along the edge and stitched
        # once from its middle puts the via at least 0.75mm from any other
        # net's row, which is clear of it.
        edges: Dict[Tuple[int, int], List["pcbnew.PAD"]] = {}
        for pad in fp.Pads():
            if pad.GetAttribute() != pcbnew.PAD_ATTRIB_SMD or not pad.GetNumber():
                continue
            pos = pad.GetPosition()
            dx, dy = pos.x - centre.x, pos.y - centre.y
            # Straight out from the package, along whichever axis the pad's
            # own edge faces.
            if abs(dx) > abs(dy):
                step = (1 if dx > 0 else -1, 0)
            else:
                step = (0, 1 if dy > 0 else -1)
            edges.setdefault(step, []).append(pad)

        for step, edge_pads in edges.items():
            along = (lambda p: p.GetPosition().y) if step[0] else (lambda p: p.GetPosition().x)
            edge_pads.sort(key=along)
            runs: List[List["pcbnew.PAD"]] = []
            for pad in edge_pads:
                if (runs and runs[-1][-1].GetNetname() == pad.GetNetname()
                        and along(pad) - along(runs[-1][-1]) <= mm(0.55)):
                    runs[-1].append(pad)
                else:
                    runs.append([pad])

            # GND last. Two adjacent pads on different planed nets cannot both
            # fan straight out -- each one's via sits 0.5mm off the other's
            # stub -- so whichever goes first takes the site. GND can do
            # without one: the F.Cu pour reaches the outer end of its pad.
            # +5V has no outer-layer pour and nothing else to fall back on, and
            # on U4's bottom edge (pins 33 GND, 34 +5V) taking GND first left
            # pin 34 boxed in by pin 33's via on every routing attempt.
            runs.sort(key=lambda r: r[0].GetNetname() == "GND")
            for run in runs:
                name = run[0].GetNetname()
                if name not in planed:
                    continue
                first, last = run[0].GetPosition(), run[-1].GetPosition()
                # The stub leaves from the middle of the run: a pad centre for
                # an odd run, the bridge between the two middle pads for an
                # even one.
                origin = pcbnew.VECTOR2I((first.x + last.x) // 2, (first.y + last.y) // 2)

                def at(base: "pcbnew.VECTOR2I", out_mm: float, side_mm: float = 0.0) -> "pcbnew.VECTOR2I":
                    # `out` along the edge's outward step, `side` along the edge.
                    lateral = (0, 1) if step[0] else (1, 0)
                    return pcbnew.VECTOR2I(base.x + int(step[0] * mm(out_mm) + lateral[0] * mm(side_mm)),
                                           base.y + int(step[1] * mm(out_mm) + lateral[1] * mm(side_mm)))

                # Straight out first. Failing that, a dogleg into an unused
                # neighbour's row: out just past the pad end, 45 degrees across
                # one pitch, then out to the via. Only towards a pad with no
                # net -- that row carries no escaping signal to block. U4's pin
                # 33 (GND) needs it: pin 34's +5V via is 0.5mm away, but pin 32
                # is NC, and its row is free.
                candidates = [[origin, at(origin, d)] for d in (1.6, 2.0, 2.4, 2.8)]
                if len(run) == 1:
                    idx = edge_pads.index(run[0])
                    for side in (-1, 1):
                        j = idx + side
                        if not 0 <= j < len(edge_pads):
                            continue
                        other = edge_pads[j].GetNetname()
                        if other and not other.startswith("unconnected-"):
                            continue
                        pitch = (along(edge_pads[j]) - along(run[0])) / 1e6
                        knee = at(origin, 0.5)
                        # Half a pitch first: on U4's bottom edge pin 33 sits
                        # between pin 31's and pin 34's +5V stubs, 1.5mm
                        # apart, and the one place a via clears both is
                        # midway. A full pitch would put it 0.5mm from pin
                        # 31's stub.
                        for frac in (0.5, 1.0):
                            across = at(knee, abs(pitch) * frac, pitch * frac)
                            candidates += [[origin, knee, across, at(across, d)] for d in (0.4, 0.6, 0.8, 1.2, 1.6)]
                for points in candidates:
                    v = points[-1]
                    vx, vy = v.x, v.y
                    segs = list(zip(points, points[1:]))
                    spot = pcbnew.BOX2I(pcbnew.VECTOR2I(vx - clear, vy - clear),
                                        pcbnew.VECTOR2I(2 * clear, 2 * clear))
                    if any(box.Intersects(spot) and net != name for box, net in obstacles):
                        continue
                    if not hole_clear(vx, vy):
                        continue
                    if not fanout_clear(name, segs, v):
                        continue
                    if len(points) > 2 and not legs_clear_of_pads(name, segs[1:]):
                        continue
                    make_via(board, nets[name], vx, vy)
                    holes.append((vx, vy, mm(VIA_DRILL)))
                    if len(run) > 1:
                        add_track(name, first, last)
                    for a, b in segs:
                        add_track(name, a, b)
                    fanouts.append((name, segs, v))
                    placed += 1
                    break
                else:
                    # Not fatal -- the router can still reach the plane from
                    # here -- but no longer silent. Three of U4's thirteen
                    # power pads used to go without a fanout and nothing said
                    # so; pin 45 then came back from routing as a GND pad
                    # joined to nothing but a 1.8mm2 sliver of F.Cu pour.
                    pins = ",".join(p.GetNumber() for p in run)
                    print(f"note: no fanout site for {ref} pin(s) {pins} ({name}); left to the router")
    return placed


def add_stitching_vias(board: "pcbnew.BOARD", gnd_net: "pcbnew.NETINFO_ITEM") -> int:
    """Tie the two GND pours together with a grid of vias across the board.

    Keeps the pours at the same potential everywhere rather than only where a
    component happens to bridge them. Runs after routing, so candidates are
    rejected against any footprint's courtyard (a via under a part is a
    fabrication problem, not a DRC one, so nothing downstream would catch it),
    any pad, and any existing track or via.
    """
    # One box per footprint, not one per courtyard graphic: a courtyard drawn
    # as four separate line segments has four thin bounding boxes whose union
    # is the outline only, leaving the part's whole interior looking free.
    #
    # Inflated once, here, and never inside the candidate loop. BOX2I.Inflate()
    # grows the box in place and returns *itself*, so `bb.Inflate(clear)` in the
    # per-candidate test grew the same boxes again on every candidate that
    # reached them: the boxes ratcheted outwards until they covered the board
    # and every remaining site was rejected. See README.md's "The stitching
    # grid was one column of nine vias".
    clear = mm(VIA_DIAMETER / 2 + 0.3)
    keepouts = [box for _ref, box in courtyard_boxes(board)]
    keepouts += [pad.GetBoundingBox() for fp in board.GetFootprints() for pad in fp.Pads()]
    for box in keepouts:
        box.Inflate(clear)

    # Rule areas -- the isolation band and the antenna keepout -- forbid vias
    # outright. DRC reports a via inside one as items_not_allowed.
    rule_areas = [z for z in board.Zones() if z.GetIsRuleArea() and z.GetDoNotAllowVias()]
    for fp in board.GetFootprints():
        rule_areas += [z for z in fp.Zones() if z.GetIsRuleArea() and z.GetDoNotAllowVias()]

    # Copper obstacles are tested as (start, end, half-width) segments rather
    # than bounding boxes. A diagonal track's bounding box is a poor stand-in
    # for the track: it is far too big in the empty corners, so box-based
    # rejection throws away good via sites, and a via placed just off the
    # box's edge can still land on the copper. Six shorts got through that
    # way. Point-to-segment distance is exact and no harder.
    segments = []
    for item in board.GetTracks():
        if isinstance(item, pcbnew.PCB_VIA):
            pos = item.GetPosition()
            segments.append((pos, pos, item.GetWidth(pcbnew.F_Cu) / 2))
        else:
            segments.append((item.GetStart(), item.GetEnd(), item.GetWidth() / 2))

    def clear_of_copper(pt: "pcbnew.VECTOR2I", need: float) -> bool:
        for start, end, half_width in segments:
            dx, dy = end.x - start.x, end.y - start.y
            length_sq = dx * dx + dy * dy
            if length_sq == 0:
                t = 0.0
            else:
                t = ((pt.x - start.x) * dx + (pt.y - start.y) * dy) / length_sq
                t = max(0.0, min(1.0, t))
            near_x, near_y = start.x + t * dx, start.y + t * dy
            if (pt.x - near_x) ** 2 + (pt.y - near_y) ** 2 < (need + half_width) ** 2:
                return False
        return True

    count = 0
    margin = ZONE_INSET + VIA_DIAMETER
    # Left edge of the grid is SELV_MIN, not the board edge: the pour only
    # exists on the isolated side, so a stitching via anywhere left of the
    # barrier would be a GND via with no plane to tie together and copper
    # where the barrier says there is none.
    # SELV_MIN plus the via's own radius and clearance: the limit applies to
    # the copper edge, not the centre, and a via centred on the line hangs
    # 0.3mm into the band. check_isolation_barrier() caught exactly this.
    x_start = max(margin, SELV_MIN + VIA_DIAMETER / 2 + 0.2)
    span = BOARD_W - margin - x_start
    xs = [x_start + i * STITCH_PITCH for i in range(int(span // STITCH_PITCH) + 1)]
    ys = [margin + i * STITCH_PITCH for i in range(int((BOARD_H - 2 * margin) // STITCH_PITCH) + 1)]
    for x in xs + [BOARD_W - margin]:
        for y in ys + [BOARD_H - margin]:
            pt = pcbnew.VECTOR2I(mm(x), mm(y))
            if any(bb.Contains(pt) for bb in keepouts):
                continue
            if any(area.HitTestFilledArea(pcbnew.F_Cu, pt, 0) or area.Outline().Collide(pt, mm(VIA_DIAMETER / 2 + 0.2))
                   for area in rule_areas):
                continue
            if not clear_of_copper(pt, clear):
                continue
            if HEAT_AREA[0] < x < HEAT_AREA[2] and HEAT_AREA[1] < y < HEAT_AREA[3]:
                continue  # a GND via there is a hole in U4's heat copper
            make_via(board, gnd_net, pt.x, pt.y)
            count += 1
    return count


def courtyard_boxes(board: "pcbnew.BOARD") -> List[Tuple[str, "pcbnew.BOX2I"]]:
    """(ref, courtyard bounding box) for every footprint that has a courtyard."""
    boxes = []
    for fp in board.GetFootprints():
        parts = [
            item.GetBoundingBox()
            for item in fp.GraphicalItems()
            if item.GetLayerName() in ("F.Courtyard", "B.Courtyard")
        ]
        if not parts:
            continue
        box = parts[0]
        for bb in parts[1:]:
            box.Merge(bb)
        boxes.append((fp.GetReference(), box))
    return boxes


# Exposed pads whose net is not a plane's: a copper island of the pad's own net
# under the part, on the inner GND layer and on B.Cu, for its thermal vias to
# land on. ref -> (pad number, margin in mm beyond the pad).
#
# U4's exposed pad is ST_VSSA, not GND. ST7580 datasheet Table 2: "Electrically
# connected to VSSA. It is recommended that the exposed pad be thermally
# connected to a copper ground plane"; Figure 9 ties it to VSSA and VSS and
# reaches GND only through a ferrite bead. And Table 5's 50 C/W is "mounted on
# a 2-side + vias PCB with a ground dissipating area on the bottom side". So
# the area the vias need is VSSA, and until REV 0.7 there was none: the plane
# under them is GND, which cut clearance around all sixteen, and DRC called
# them dangling. 0.5mm past the pad keeps the one on In1 inside U4's own pin
# ring, clear of the GND and +5V fanout vias that sit 1.6mm outside it. The one
# on B.Cu is HEAT_AREA.
THERMAL_ISLANDS = {"U4": ("49", 0.5)}
THERMAL_ISLAND_LAYERS = (pcbnew.In1_Cu, pcbnew.B_Cu)


def add_thermal_islands(board: "pcbnew.BOARD", nets: Dict[str, "pcbnew.NETINFO_ITEM"]) -> int:
    count = 0
    for ref, (pad_number, margin) in THERMAL_ISLANDS.items():
        fp = board.FindFootprintByReference(ref)
        pad = next((p for p in fp.Pads() if p.GetNumber() == pad_number), None)
        if pad is None:
            raise SystemExit(f"{ref} has no pad {pad_number} -- cannot add its thermal island")
        net = nets.get(pad.GetNetname())
        box = pad.GetBoundingBox()
        left, top = box.GetLeft() / 1e6 - margin, box.GetTop() / 1e6 - margin
        right, bottom = box.GetRight() / 1e6 + margin, box.GetBottom() / 1e6 + margin
        for layer in THERMAL_ISLAND_LAYERS:
            if layer == pcbnew.B_Cu:
                left, top, right, bottom = HEAT_AREA
            zone = pcbnew.ZONE(board)
            zone.SetLayer(layer)
            zone.SetNet(net)
            zone.SetIsFilled(False)
            # Above the GND pour and the GND plane, which flow around it.
            zone.SetAssignedPriority(10)
            zone.SetPadConnection(pcbnew.ZONE_CONNECTION_FULL)
            zone.SetLocalClearance(mm(0.2))
            zone.SetMinThickness(mm(0.2))
            zone.SetZoneName(f"thermal-{ref}")
            outline = zone.Outline()
            outline.NewOutline()
            for x, y in ((left, top), (right, top), (right, bottom), (left, bottom)):
                outline.Append(mm(x), mm(y))
            board.Add(zone)
            count += 1
    return count


def pour_ground(board_path: str) -> None:
    """Add the GND pours, stitch them, and fill -- on an already-routed board.

    Deliberately a separate step run *after* Freerouting, not part of the
    placement pass. Zones present at DSN-export time become Specctra planes,
    and the router then treats GND as already-connected and lays no GND copper
    at all -- which leaves every ground connection depending on the pour
    reaching that exact pad. On a dense two-layer board it does not: routing
    chops the F.Cu pour into islands, and DRC found 16 GND fragments and pads
    stranded that way. Routing GND as ordinary traces first and pouring on top
    gives connectivity the router can guarantee, with the pour's lower
    impedance and thermal path on top of it rather than instead of it.

    Filling has to happen on a board loaded from disk: ZONE_FILLER segfaults
    on one built by CreateEmptyBoard, since it reaches for design settings
    that only exist once a board is loaded together with its .kicad_pro.
    `kicad-cli pcb drc` does not fill zones itself, so an unfilled board
    reports every GND pad as unconnected.
    """
    board = pcbnew.LoadBoard(board_path)
    gnd = board.FindNet("GND")
    if gnd is None:
        raise SystemExit("board has no GND net")
    # Rule areas are expected here -- build_pcb.py puts the isolation barrier
    # and the antenna keepout in at placement time, and they have to survive
    # into the routed board or the DSN loses them. It is a *filled* zone that
    # would mean this step had already run.
    already = [z for z in board.Zones()
               if not z.GetIsRuleArea() and not z.GetZoneName().startswith("plane-")]
    if already:
        raise SystemExit("board already has ground zones -- regenerate it with build_pcb.py first")

    add_gnd_zones(board, gnd)
    nets_by_name = {n.GetNetname(): n for n in board.GetNetInfo().NetsByName().values()}
    add_plane_zones(board, nets_by_name)
    add_thermal_islands(board, nets_by_name)
    stitches = add_stitching_vias(board, gnd)
    board.BuildConnectivity()
    copper_zones = [z for z in board.Zones() if not z.GetIsRuleArea()]
    if not pcbnew.ZONE_FILLER(board).Fill(copper_zones):
        raise SystemExit("zone fill failed")
    board.Save(board_path)
    areas = ", ".join(
        f"{board.GetLayerName(z.GetLayer())} {z.GetFilledArea() / 1e12:.0f}mm2" for z in copper_zones
    )
    print(f"poured GND: {areas}, {stitches} stitching vias")


# The two ends of T1's mains winding. Its pads touch the barrier's keepout, and
# at 2.5mm clearance the autorouter never found the way out of there, so these
# are laid by hand: (net, layer, width, points in mm).
#
# And U4's two ground pins on its lower edge, straight to the pad under the
# chip. The router lays the pins beside them first and then finds no way: five
# of seven attempts ended with pin 25 as the only thing unconnected.
FIXED_TRACKS = (
    ("/AC_N", pcbnew.F_Cu, 1.0, ((30.92, 8.19), (23.185, 8.19), (22.125, 9.25))),
    ("/PLC_LINE", pcbnew.F_Cu, 1.0, ((30.92, 15.81), (30.0, 15.81), (14.01, 31.8), (10.2, 31.8))),
    ("/PLC_LINE_X1", pcbnew.F_Cu, 1.0, ((11.2, 25.35), (5.5, 25.35), (3.8, 27.05), (3.8, 31.8), (4.12, 38.8))),
    # Everything else on 230 V. The autorouter knows the 2.5mm between these
    # nets, but came out 0.01mm short of it. In the order of the current: plug,
    # fuse, then varistor, C17, bleeders and choke; behind the choke C36 and U1.
    ("/AC_L_IN", pcbnew.F_Cu, 1.0, ((15.81, 57.05), (18.65, 57.05), (26.0, 49.7))),
    ("/AC_L", pcbnew.B_Cu, 1.0, ((26.0, 27.1), (26.0, 23.9), (18.875, 16.75))),
    ("/AC_L", pcbnew.F_Cu, 1.0, ((18.875, 16.75), (11.2, 2.85))),
    ("/AC_L", pcbnew.B_Cu, 1.0, ((26.0, 27.1), (20.5, 32.6), (20.5, 60.95), (17.05, 64.4))),
    ("/AC_L", pcbnew.B_Cu, 1.0, ((14.58, 48.2), (14.58, 44.5), (20.5, 44.5))),
    ("/AC_N", pcbnew.F_Cu, 1.0, ((8.19, 57.05), (4.55, 60.69), (4.55, 64.4))),
    ("/AC_N", pcbnew.F_Cu, 1.0, ((8.19, 57.05), (4.42, 53.28), (4.42, 44.5), (7.5, 44.5), (13.2, 38.8), (14.28, 38.8))),
    ("/AC_N", pcbnew.B_Cu, 1.0, ((14.28, 38.8), (15.4, 37.68), (15.4, 23.0), (14.6, 20.5), (14.6, 13.0), (18.35, 9.25), (22.125, 9.25))),
    ("/AC_L_F", pcbnew.F_Cu, 1.0, ((17.05, 74.4), (18.45, 73.0), (26.1, 73.0))),
    ("/AC_L_F", pcbnew.F_Cu, 1.0, ((17.05, 74.4), (17.05, 78.95), (15.0, 81.0))),
    ("/AC_N_F", pcbnew.F_Cu, 1.0, ((4.55, 74.4), (5.0, 81.0))),
    ("/AC_N_F", pcbnew.B_Cu, 1.0, ((5.0, 81.0), (9.1, 85.1), (20.0, 85.1), (26.1, 79.0))),
    ("/ST_VSSA", pcbnew.F_Cu, 0.2, ((61.25, 15.45), (61.25, 14.95), (61.75, 14.35))),
    ("/ST_VSSA", pcbnew.F_Cu, 0.2, ((66.25, 15.45), (66.25, 14.95), (65.75, 14.35))),
    # The 5V from the HLK-5M05, up to 1A, past C1 to D5.
    ("/PSU_5V", pcbnew.B_Cu, 1.0, ((59.7, 85.0), (59.7, 70.13), (67.03, 62.8))),
    ("/PSU_5V", pcbnew.F_Cu, 0.4, ((67.03, 62.8), (67.1, 62.7), (67.1, 49.6), (67.1, 46.48), (65.92, 45.3), (64.6, 45.3), (60.52, 45.3))),
    ("/PSU_5V", pcbnew.F_Cu, 1.0, ((67.1, 62.7), (67.1, 49.6))),      # wide but for the
    ("/PSU_5V", pcbnew.F_Cu, 1.0, ((64.6, 45.3), (60.52, 45.3))),     # narrow place at C7
    # The 12.6V converter. The MT3608's data sheet: capacitors close to the
    # chip, the main current's tracks short and wide, "must be strictly
    # followed". What switches 1.2 million times a second runs from U5's pin 1
    # through D8 and C9 back to pin 2. Up to REV 1.3, D8 and C9 were 28mm apart.
    ("/BOOST_SW", pcbnew.F_Cu, 0.8, ((80.86, 61.05), (80.6, 57.9))),
    ("/BOOST_SW", pcbnew.F_Cu, 1.0, ((80.6, 57.9), (84.75, 56.2))),
    ("/+12V", pcbnew.F_Cu, 1.0, ((76.6, 57.9), (77.3, 60.825))),
    ("GND", pcbnew.F_Cu, 0.6, ((80.86, 62.0), (79.3, 62.0), (77.3, 63.775))),
    ("GND", pcbnew.F_Cu, 0.6, ((77.3, 63.775), (77.3, 65.6))),
    ("GND", pcbnew.F_Cu, 0.6, ((77.3, 63.775), (75.5, 63.775))),
    ("+5V", pcbnew.F_Cu, 0.6, ((83.14, 62.0), (84.0, 62.0), (85.6, 61.425))),
    ("+5V", pcbnew.F_Cu, 0.8, ((85.6, 61.425), (87.5, 61.425), (88.4, 61.425))),
    ("+5V", pcbnew.F_Cu, 0.8, ((90.25, 56.2), (92.6, 56.2), (92.6, 57.2))),
    ("GND", pcbnew.F_Cu, 0.6, ((85.6, 64.375), (87.4, 64.375))),
    # The modem's amplifier: C26, D10 and U4's pad meet in the copper below.
    ("/ST_VSSA", pcbnew.F_Cu, 1.0, ((64.5, 26.0), (64.2, 27.6), (64.0, 29.2))),
    ("/ST_VSSA", pcbnew.F_Cu, 0.6, ((64.0, 29.2), (65.9, 29.2))),
)
# Vias at the ends or corners of those.
FIXED_VIAS = (
    ("GND", 77.3, 65.6), ("GND", 75.5, 63.775), ("GND", 87.4, 64.375),
    ("+5V", 87.5, 61.425), ("+5V", 88.4, 61.425), ("+5V", 92.6, 56.2), ("+5V", 92.6, 57.2),
    ("/ST_VSSA", 64.2, 27.6), ("/ST_VSSA", 65.9, 29.2),
)


def add_fixed_tracks(board: "pcbnew.BOARD", nets: Dict[str, "pcbnew.NETINFO_ITEM"]) -> None:
    for net_name, layer, width, points in FIXED_TRACKS:
        for x, y in (points[0], points[-1]):
            at = pcbnew.VECTOR2I(mm(x), mm(y))
            if (net_name, x, y) in FIXED_VIAS:
                continue
            if not any(p.GetNetname() == net_name and p.HitTest(at) for p in (*board.GetPads(), *board.GetTracks())):
                raise SystemExit(f"FIXED_TRACKS: no pad of {net_name} at ({x}, {y}) -- placement has moved")
        for (x1, y1), (x2, y2) in zip(points, points[1:]):
            track = pcbnew.PCB_TRACK(board)
            track.SetStart(pcbnew.VECTOR2I(mm(x1), mm(y1)))
            track.SetEnd(pcbnew.VECTOR2I(mm(x2), mm(y2)))
            track.SetWidth(mm(width))
            track.SetLayer(layer)
            track.SetNet(nets[net_name])
            track.SetLocked(True)
            board.Add(track)
    for net_name, x, y in FIXED_VIAS:
        make_via(board, nets[net_name], mm(x), mm(y))


def add_silkscreen(board: "pcbnew.BOARD") -> List[str]:
    """BOARD_TEXTS, then every designator where it covers nothing.

    A designator that has no free place beside its part is left off the
    silkscreen and returned: half of one, printed over a pad, reads worse than
    none. Every part has its designator on F.Fab, the assembly drawing.
    """
    gap = mm(0.18)
    taken = []

    def note(box: "pcbnew.BOX2I") -> None:
        taken.append((box.GetLeft() - gap, box.GetTop() - gap, box.GetRight() + gap, box.GetBottom() + gap))

    for fp in board.GetFootprints():
        for pad in fp.Pads():
            note(pad.GetBoundingBox())
        for item in fp.GraphicalItems():
            if item.GetLayer() != pcbnew.F_SilkS:
                continue
            box = item.GetBoundingBox()
            # A diagonal's or a big outline's box covers what the line does
            # not; walk along long lines instead.
            if isinstance(item, pcbnew.PCB_SHAPE) and item.GetShape() == pcbnew.SHAPE_T_SEGMENT:
                a, b = item.GetStart(), item.GetEnd()
                steps = max(1, int(math.hypot(b.x - a.x, b.y - a.y) / mm(0.3)))
                for i in range(steps + 1):
                    x, y = a.x + (b.x - a.x) * i // steps, a.y + (b.y - a.y) * i // steps
                    w = item.GetWidth() // 2
                    taken.append((x - w - gap, y - w - gap, x + w + gap, y + w + gap))
            else:
                note(box)

    def free(box: "pcbnew.BOX2I") -> bool:
        left, top, right, bottom = box.GetLeft(), box.GetTop(), box.GetRight(), box.GetBottom()
        if left < mm(0.6) or top < mm(0.6) or right > mm(BOARD_W - 0.6) or bottom > mm(BOARD_H - 0.6):
            return False
        return not any(left < r and right > l and top < b and bottom > t for l, t, r, b in taken)

    def shape(text, size: float) -> None:
        text.SetTextSize(pcbnew.VECTOR2I(mm(size), mm(size)))
        text.SetTextThickness(mm(size * 0.15))

    for content, x, y, size, *angle in BOARD_TEXTS:
        text = pcbnew.PCB_TEXT(board)
        text.SetText(content)
        text.SetLayer(pcbnew.F_SilkS)
        shape(text, size)
        text.SetPosition(pcbnew.VECTOR2I(mm(x), mm(y)))
        text.SetTextAngleDegrees(angle[0] if angle else 0)
        board.Add(text)
        if not free(text.GetBoundingBox()):
            raise SystemExit(f"BOARD_TEXTS: {content!r} covers something")
        note(text.GetBoundingBox())

    hidden = []
    bodies = {ref: box for ref, box in courtyard_boxes(board)}
    for fp in sorted(board.GetFootprints(), key=lambda f: f.GetReference()):
        body = bodies.get(fp.GetReference()) or fp.GetBoundingBox(False)
        text = fp.Reference()
        text.SetKeepUpright(False)
        cx, cy = body.GetCenter().x, body.GetCenter().y
        for size in (1.0, 0.8):
            shape(text, size)
            placed = False
            for angle in (0, 90):
                text.SetTextAngleDegrees(angle)
                box = text.GetBoundingBox()
                w, h = box.GetWidth() // 2, box.GetHeight() // 2
                dx, dy = body.GetWidth() // 2 + w, body.GetHeight() // 2 + h
                spots = [(cx, cy - dy), (cx, cy + dy), (cx + dx, cy), (cx - dx, cy)]
                spots.append((cx, cy))  # under the part, where the board is free
                spots += [(cx + k * dx // 2, cy + side * dy) for k in (-1, 1) for side in (-1, 1)]
                for x, y in spots:
                    text.SetPosition(pcbnew.VECTOR2I(x, y))
                    if free(text.GetBoundingBox()):
                        placed = True
                        break
                if placed:
                    break
            if placed:
                break
        if placed:
            note(text.GetBoundingBox())
        else:
            text.SetVisible(False)
            hidden.append(fp.GetReference())
    return hidden


def check_on_board(board: "pcbnew.BOARD") -> None:
    """Fail the build if any footprint's courtyard leaves the board outline.

    Added after moving the JTAG header to the top edge without checking its
    height: 13.79mm upright, centred at y=4.6, put a third of it past y=0. A
    whole routing run went by before anything noticed, and what noticed was
    the repair router reporting an unconnected item at y=-0.58. DRC does flag
    copper outside the outline -- but only after a full route, and this is one
    line of arithmetic at placement time.
    """
    off = []
    for fp in board.GetFootprints():
        bb = fp.GetCourtyard(pcbnew.F_CrtYd).BBox()
        if (bb.GetLeft() < 0 or bb.GetTop() < 0
                or bb.GetRight() > mm(BOARD_W) or bb.GetBottom() > mm(BOARD_H)):
            off.append(
                f"{fp.GetReference()}: x {bb.GetLeft()/1e6:.2f}..{bb.GetRight()/1e6:.2f}, "
                f"y {bb.GetTop()/1e6:.2f}..{bb.GetBottom()/1e6:.2f}"
            )
    if off:
        raise SystemExit(
            f"Footprints outside the {BOARD_W}x{BOARD_H}mm outline:\n  " + "\n  ".join(off)
        )


def check_isolation_barrier(board: "pcbnew.BOARD") -> None:
    """Fail the build if any pad lands in, or on the wrong side of, the barrier.

    Checked on pad bounding boxes rather than pad centres, because it is the
    copper edge that matters for creepage, and checked for every pad on the
    board rather than only the parts thought of as "mains" -- the point of a
    geometric check is that it does not depend on anyone having classified the
    part correctly.

    DRC will not do this. KiCad has no concept of a mains barrier: to it the
    band is empty board area, and copper placed in it is legal.
    """
    mains_nets = set(MAINS_NETS)
    problems = []
    for fp in board.GetFootprints():
        ref = fp.GetReference()
        for pad in fp.Pads():
            net = pad.GetNetname()
            if not net:
                continue
            bb = pad.GetBoundingBox()
            left, right = bb.GetLeft() / 1e6, bb.GetRight() / 1e6
            if net in mains_nets:
                if right > MAINS_MAX:
                    problems.append(
                        f"{ref} pad {pad.GetNumber()} ({net}) reaches x={right:.2f}, "
                        f"past the mains limit {MAINS_MAX:.2f}"
                    )
            elif left < SELV_MIN:
                problems.append(
                    f"{ref} pad {pad.GetNumber()} ({net}) starts at x={left:.2f}, "
                    f"left of the isolated limit {SELV_MIN:.2f}"
                )
    # Copper, not just pads. On the placed board there is none of it yet, but
    # this same function runs again after routing, where it is the only thing
    # standing between the design and a track that took a shortcut through the
    # band. A track is checked along its whole length, not at its endpoints: a
    # segment from one side of the board to the other has both ends legal.
    for item in board.GetTracks():
        net = item.GetNetname()
        if not net:
            continue
        if isinstance(item, pcbnew.PCB_VIA):
            pos = item.GetPosition()
            half = item.GetWidth(pcbnew.F_Cu) / 2
            lo = hi = pos.x
        else:
            half = item.GetWidth() / 2
            lo = min(item.GetStart().x, item.GetEnd().x)
            hi = max(item.GetStart().x, item.GetEnd().x)
        lo = (lo - half) / 1e6
        hi = (hi + half) / 1e6
        what = "via" if isinstance(item, pcbnew.PCB_VIA) else "track"
        if net in mains_nets:
            if hi > MAINS_MAX:
                problems.append(f"{what} on {net} reaches x={hi:.2f}, past the mains limit {MAINS_MAX:.2f}")
        elif lo < SELV_MIN:
            problems.append(f"{what} on {net} reaches x={lo:.2f}, left of the isolated limit {SELV_MIN:.2f}")

    # Filled copper. This is the case the barrier is most exposed to, because
    # it is the one nobody looks at: a zone is not a track, so it appears in no
    # routing review and in no ratsnest. add_gnd_zones() clips the pour to the
    # isolated side by construction, and this is what proves it did.
    for zone in board.Zones():
        if zone.GetIsRuleArea():
            continue
        net = zone.GetNetname()
        for layer in (pcbnew.F_Cu, pcbnew.B_Cu):
            # GetFilledPolysList throws on a layer the zone is not on, rather
            # than returning empty.
            if not zone.IsOnLayer(layer):
                continue
            poly = zone.GetFilledPolysList(layer)
            if poly.IsEmpty():
                continue
            bb = poly.BBox()
            lo, hi = bb.GetLeft() / 1e6, bb.GetRight() / 1e6
            if net in mains_nets:
                if hi > MAINS_MAX:
                    problems.append(f"filled zone on {net} reaches x={hi:.2f}, past the mains limit {MAINS_MAX:.2f}")
            elif lo < SELV_MIN:
                problems.append(f"filled zone on {net} reaches x={lo:.2f}, left of the isolated limit {SELV_MIN:.2f}")

    if problems:
        raise SystemExit(
            "Isolation barrier violated:\n  " + "\n  ".join(problems[:20])
            + (f"\n  ... and {len(problems) - 20} more" if len(problems) > 20 else "")
        )

    crossing = sorted(
        fp.GetReference() for fp in board.GetFootprints()
        if {p.GetNetname() for p in fp.Pads()} & mains_nets
        and {p.GetNetname() for p in fp.Pads()} - mains_nets - {""}
    )
    if crossing != sorted(BARRIER_CROSSING):
        raise SystemExit(
            f"Parts with pads on both sides of the barrier: {crossing}, "
            f"expected exactly {sorted(BARRIER_CROSSING)}"
        )


def check_courtyard_overlaps(board: "pcbnew.BOARD") -> None:
    """Fail the build if any two footprints' courtyards overlap.

    DRC catches this too, but only once someone runs it; placement is
    generated, so it is cheaper to refuse to write a colliding board at all.
    """
    boxes = courtyard_boxes(board)
    clashes = []
    for i, (ref_a, box_a) in enumerate(boxes):
        for ref_b, box_b in boxes[i + 1:]:
            if box_a.Intersects(box_b):
                clashes.append(f"{ref_a} <-> {ref_b}")
    if clashes:
        raise SystemExit("Courtyard overlaps in PLACEMENT:\n  " + "\n  ".join(clashes))


# Manufacturing constraints, written into the board's design rules so DRC
# enforces them. KiCad's minimums default to zero -- the Main Board carried
# m_TrackMinWidth = 0.0 and m_MinClearance = 0.0 all the way through routing,
# so a 0.05mm trace would have passed every check this project runs.
#
# Four layers on the same 1.6mm FR-4 as Board 2. Inner copper on a standard
# 4-layer stack is lighter than outer, which does not affect this board: the
# inner layers carry only planes, and every current-carrying trace -- the
# 1.0mm mains nets included -- is on an outer layer at 1oz, which is what the
# IPC-2221 widths in NETCLASSES assume.
#
# The minimums are what the board already uses, promoted from convention to
# rule. Not a claim about any fab's capability; confirming them against the
# chosen manufacturer is a separate step, listed in the README.
STACKUP = {
    "thickness_mm": 1.6,
    "copper_weight_outer_oz": 1,
    "copper_weight_inner_oz": 0.5,
    # The process floor, not the design rule: the Default netclass is still
    # 0.2mm/0.2mm and governs everything outside ESCAPE_AREAS. This is 0.15
    # so the U4 escape rule below is legal at all -- KiCad holds every rule,
    # custom ones included, to these minimums. JLCPCB's standard four-layer
    # process goes to 0.09mm, so 0.15mm is not a special order.
    "min_track_mm": 0.15,
    "min_clearance_mm": 0.15,
    "min_via_diameter_mm": 0.6,
    "min_via_drill_mm": 0.3,
    "min_hole_to_hole_mm": 0.25,
    "min_annular_ring_mm": 0.15,
}


def apply_stackup(board: "pcbnew.BOARD") -> None:
    """Write STACKUP into the board's design rules so DRC enforces it."""
    ds = board.GetDesignSettings()
    ds.SetBoardThickness(mm(STACKUP["thickness_mm"]))
    ds.m_TrackMinWidth = mm(STACKUP["min_track_mm"])
    ds.m_MinClearance = mm(STACKUP["min_clearance_mm"])
    ds.m_ViasMinSize = mm(STACKUP["min_via_diameter_mm"])
    ds.m_MinThroughDrill = mm(STACKUP["min_via_drill_mm"])
    ds.m_HoleToHoleMin = mm(STACKUP["min_hole_to_hole_mm"])
    ds.m_ViasMinAnnularWidth = mm(STACKUP["min_annular_ring_mm"])


def add_board_outline(board: "pcbnew.BOARD") -> None:
    pts = [(0, 0), (BOARD_W, 0), (BOARD_W, BOARD_H), (0, BOARD_H), (0, 0)]
    for (x1, y1), (x2, y2) in zip(pts, pts[1:]):
        seg = pcbnew.PCB_SHAPE(board)
        seg.SetShape(pcbnew.SHAPE_T_SEGMENT)
        seg.SetStart(pcbnew.VECTOR2I(mm(x1), mm(y1)))
        seg.SetEnd(pcbnew.VECTOR2I(mm(x2), mm(y2)))
        seg.SetLayer(pcbnew.Edge_Cuts)
        seg.SetWidth(mm(0.15))
        board.Add(seg)


# ---------------------------------------------------------------------- #
# Placement plan: ref -> (x_mm, y_mm, rotation_degrees, expected_value)
#
# `expected_value` is checked against the netlist's own value field for that
# refdes before anything is placed. This dict is keyed by reference
# designator, so it is only correct as long as build_schematic.py assigns
# the same refdes to the same part -- which it did NOT for one revision:
# refdes used to be auto-numbered by call order, so inserting the IP5306's
# inductor and snubber mid-file renumbered every later R and C by +1 and
# silently swapped their board positions (README.md, "Reference-designator
# drift"). build_schematic.py now declares every refdes explicitly, and this
# check is the second lock on the same door: if the two files ever disagree
# again, placement fails loudly instead of quietly building a wrong board.
#
# Board is 100x92mm. Layout groups
# by subsystem, edge connectors facing outward for case cutouts:
#   - left edge: USB-C power in, battery connector
#   - top edge: display / keyboard-controller / keyboard-backlight headers
#     (these route up into the clamshell's lid/base)
#   - right edge: microSD card slot
#   - bottom edge: speaker header
#   - center: MCU with crystal/reset/boot/SWD around it
#   - center-right: SPI flash/SRAM + RTC (near the MCU's SPI1/I2C1 pins)
#   - lower-right: ESP32-C3 module (its antenna leaves on a cable from the
#     module's own jack, so no antenna connector is placed on the board)
#   - lower-center: audio amp + keyboard-backlight FET, near the speaker
#     and keyboard-backlight headers they feed
# ---------------------------------------------------------------------- #

#
# Coordinates below were derived programmatically (a small shelf-packing
# script, not hand-guessed) from each footprint's REAL courtyard size, to
# guarantee zero courtyard overlaps before ever loading pcbnew -- a first
# hand-placed attempt at these positions produced 7 courtyard overlaps and
# several net-shorting clearance violations once real footprint sizes
# (e.g. the CR2032 holder's actual 27x24mm body, far bigger than its
# schematic symbol suggests) were taken into account.
PLACEMENT: Dict[str, Tuple[float, float, float, str]] = {
    # (courtyard-centre x, courtyard-centre y, rotation, expected schematic value)
    #
    # The fourth field is not documentation. build_pcb.py refuses to write a
    # board when it disagrees with the netlist, because the Main Board silently
    # placed a dozen parts in each other's positions when this dict drifted out
    # of step with the schematic's refdes assignment -- crystal load caps 51mm
    # from their crystal, and nothing caught it until a design-review pass.
    #
    # Coordinates started from a two-region packer (mains left of the barrier,
    # isolated right of it) that scored each candidate slot by distance to the
    # centroid of the parts it is actually connected to, then were grouped by
    # hand. Sizes come from each footprint's real courtyard, measured through
    # pcbnew -- not guessed.

    # --- Mains side: everything here is at line potential ---------------- #
    # x 0..32.02. The Mains netclass is 1.0mm track at 2.5mm clearance, 6mm of
    # channel per trace, so the varistor, the X1 capacitor and the fuse stand
    # on end and leave channels between them.
    # Order down the left edge follows the signal: the coupling path to the
    # line at the top, mains entry below it, the AC-DC module at the bottom.
    # F1 lies between J1 and everything else.
    "C17": (11.2, 14.1, 90, "150nF X1"),      # X1 safety cap into AC_L
    "L3": (7.0, 31.8, 180, "12uH"),          # coupling series inductor
    "D1": (9.2, 38.8, 0, "P6KE15CA"),       # surge clamp behind C17
    "R22": (9.5, 44.5, 180, "1M VR25"),        # discharges C17 and C36
    "R9": (9.5, 48.2, 180, "1M VR25"),         # and again
    "J1": (12.0, 56.6, 0, "MAINS_L_N"),      # mains entry, left edge. Not further left:
                                             # the Wuerth block's silkscreen runs wider
                                             # than its courtyard.
    "RV1": (20.5, 13.0, 90, "TMOV20RP275E"),      # MOV across L/N, behind the fuse
    "F1": (26.0, 38.4, 90, "T1AH 250V"),     # 5x20 holder with cover

    # The supply's filter. L4's pins 3 and 4 face J1 and F1, and C36 stands at
    # the module's own pins.
    "L4": (10.8, 69.4, 180, "2x100mH"),
    "C36": (10.0, 81.0, 180, "100nF X2"),

    # --- The barrier itself ---------------------------------------------- #
    # Both of these have pads on both sides and are the only parts allowed to.
    # T1 sets HALF_GAP: its 10.16mm pad pitch less two 1.1mm pad radii.
    # U1's AC and DC pins are far more apart than the barrier needs.
    "T1": (36.0, 12.0, 180, "750510231"),   # rotated: secondary (10/7) faces the mains side
    "U1": (42.9, 76.0, 0, "HLK-5M05"),

    # --- ST7580 ----------------------------------------------------------- #
    # REV 1.0 moved it 8mm right and 4mm down to make room for the parts of
    # AN4068 that were missing, and put each capacitor on the side its pin
    # leaves from.
    "U4": (64.0, 12.0, 270, "ST7580"),
    "Y1": (52.5, 3.9, 0, "8MHz"),           # pins 12/13, the top-left corner
    "C2": (61.2, 2.6, 0, "100nF"),          # VDD_A
    "R6": (65.5, 2.3, 0, "10k"),            # RESETN pull-up
    # left edge, pins 16-24, from the top
    "C5": (55.5, 8.2, 0, "100nF"),          # VDD_PLL
    "FB2": (51.5, 8.3, 0, "330R 1.5A"),     # VDD_A to VDD_PLL
    "C33": (47.2, 8.4, 0, "4.7uF"),         # VDD_PLL
    "C34": (55.5, 9.8, 0, "100nF"),         # VCCA
    "C6": (51.5, 10.45, 0, "10uF"),         # VCCA
    "C24": (55.5, 11.8, 0, "10nF"),         # RX_IN series
    "R20": (51.5, 12.4, 0, "150R"),         # Rx series resistor
    "C15": (47.5, 12.6, 0, "12nF"),         # Rx resonant capacitor
    "L2": (47.5, 15.3, 0, "150uH"),         # Rx resonant inductor
    "D11": (51.9, 14.2, 0, "PESD5V0S1BA"),  # Rx clamp
    "C14": (55.5, 13.4, 0, "68pF C0G"),     # Sallen-Key shunt cap, PA_IN+
    "R14": (55.5, 15.0, 0, "270R"),         # PA current-limit resistor on CL
    "C35": (53.5, 16.6, 0, "100pF C0G"),    # CL
    "C11": (58.6, 16.9, 0, "100nF"),        # VCC, to VSS
    "C16": (47.5, 18.8, 0, "10uF/50V X5R"),  # DC block into T1's primary
    "FB1": (47.5, 22.0, 0, "30R 3A"),       # VSSA-to-GND bridge
    # transmit filter, below and left of the chip
    "R16": (51.8, 18.3, 0, "5.1k"),
    "C12": (51.8, 19.9, 0, "1nF C0G"),
    "R15": (51.8, 21.5, 0, "1k"),
    "R23": (51.8, 23.1, 0, "47k"),          # VCC/2 bias
    "R24": (51.8, 24.7, 0, "47k"),
    "C25": (51.8, 26.3, 0, "100nF"),        # TX_OUT series
    "R17": (55.5, 18.3, 0, "22k"),
    "C13": (55.5, 19.9, 0, "68pF C0G"),
    "R18": (55.5, 21.5, 0, "33k"),
    "C29": (55.5, 23.1, 0, "4.7pF C0G"),
    "R19": (55.5, 24.7, 0, "10k"),
    "C28": (55.5, 26.3, 0, "27pF C0G"),
    "C27": (55.5, 27.9, 0, "100nF"),
    # bottom edge, pins 25-35
    "C4": (61.0, 18.9, 0, "100nF"),         # VDD_REG_1V8
    "C32": (65.0, 19.0, 0, "10uF"),         # VDD_REG_1V8
    "C23": (68.8, 18.9, 0, "100nF"),        # VDDIO
    "D9": (62.5, 22.3, 0, "STPS1L30A"),     # PA_OUT to VCC
    "D10": (62.5, 26.0, 0, "STPS1L30A"),    # VSSA to PA_OUT
    "C26": (62.5, 29.2, 0, "10uF 25V"),     # VCC bulk, to VSS
    # right edge, pins 48-38, from the top
    "R36": (73.7, 8.0, 0, "10k"),           # pin 48
    "C3": (70.6, 10.25, 0, "100nF"),        # VDD_B, straight out from pin 46
    "R35": (73.7, 11.2, 0, "10k"),          # pin 44
    "R34": (73.7, 12.8, 0, "10k"),          # pin 43
    "R33": (73.7, 14.4, 0, "10k"),          # pin 42
    "R8": (73.7, 16.0, 0, "10k"),           # BR0
    "R7": (73.7, 17.6, 0, "10k"),           # BR1
    "R32": (73.7, 19.2, 0, "10k"),          # pin 31
    "C30": (70.6, 6.6, 0, "100nF"),         # VDDIO, pins 47 and 3
    "C31": (78.0, 10.0, 0, "10uF"),         # VDDIO
    "R27": (78.0, 12.8, 0, "10k"),          # T_REQ pull-up
    "R25": (78.0, 14.4, 0, "10k"),          # TXD pull-up
    "R26": (69.3, 2.3, 0, "10k"),           # TCK pull-up

    # --- ESP32-C3 --------------------------------------------------------- #
    "U2": (90.5, 28.0, 270, "ESP32-C3-MINI-1"),
    "J2": (78.0, 28.0, 0, "ESP32_UART0_PROGRAMMING"),
    "R4": (86.0, 18.77, 0, "10k"),          # EN pull-up
    "R5": (70.6, 31.77, 0, "10k"),          # IO9/BOOT pull-up
    "C18": (82.75, 20.25, 180, "1uF"),      # EN delay
    "R21": (88.5, 18.25, 90, "10k"),        # IO2 pull-up, for the start
    "C22": (90.25, 19.5, 90, "100nF"),      # U2 supply
    "C21": (92.25, 19.25, 90, "10uF"),      # U2 supply
    "R28": (86.0, 36.5, 0, "10k"),          # IO8 pull-up, for the download mode
    "R29": (90.0, 38.3, 0, "330R"),         # mains sense divider
    "R30": (90.0, 36.5, 0, "470R"),

    # --- Power tree, fed from U1's DC pads -------------------------------- #
    "U3": (57.42, 37.0, 0, "AMS1117-3.3"),   # 3V3, just above the plane split
    "C19": (49.8, 37.0, 180, "22uF 10V tantalum"),  # U3 output, for its stability
    "C20": (64.0, 37.0, 270, "10uF"),        # U3 input
    "C10": (69.7, 24.6, 0, "100uF"),         # +12V bulk (the boost output, not +5V)
    "D5": (58.52, 45.3, 0, "SS34"),         # ORing, mains supply
    "D6": (58.52, 58.8, 0, "SS34"),         # ORing, bench supply
    "D7": (50.02, 45.3, 0, "SS34"),         # supercapacitor discharge
    "D8": (78.6, 57.9, 0, "SS34"),         # boost rectifier
    "C1": (68.78, 62.8, 0, "220uF"),         # HLK output bulk
    "C7": (71.6, 47.6, 0, "1.5F 5.4V"),      # supercapacitor hold-up
    "R11": (47.8, 49.67, 0, "100R"),        # supercapacitor inrush limit
    "C8": (85.6, 62.9, 270, "22uF"),         # boost input
    "C9": (77.3, 62.3, 270, "22uF"),         # boost output
    "L1": (87.5, 56.2, 180, "22uH"),          # boost inductor
    "U5": (82.0, 62.0, 0, "MT3608"),        # 5V -> 12V boost
    "R12": (80.2, 67.6, 0, "20k"),       # boost feedback, top
    "R13": (80.2, 66.0, 0, "1k"),          # boost feedback, bottom

    # What holds the voltages if a part fails
    "D13": (70.0, 71.6, 0, "SMAJ5.0A"),     # HLK output
    "U6": (85.5, 47.0, 0, "TL431B"),        # supercapacitor
    "R38": (89.5, 46.2, 0, "11k"),
    "R39": (89.5, 48.0, 0, "10k"),
    "D12": (87.0, 66.9, 0, "BZT52C15"),     # boost output
    "R31": (91.5, 66.9, 0, "1k"),
    "R37": (91.5, 68.5, 0, "10k"),
    "Q1": (95.2, 67.4, 0, "MMBT3904"),
    "R10": (87.0, 69.0, 0, "100k"),

    "J4": (87.5, 82.0, 90, "BENCH_5V"),        # for tests, inside the case

    # --- Seen through the closed case -------------------------------------- #
    "D2": (68.4, 88.0, 0, "LED (green)"),      # power
    "D3": (77.0, 88.0, 0, "LED (amber)"),      # PLC activity
    "D4": (86.0, 88.0, 0, "LED (blue)"),       # Wi-Fi
    "R1": (72.0, 77.05, 0, "1k"),
    "R2": (71.15, 81.55, 0, "330R"),
    "R3": (87.5, 41.5, 0, "330R"),
}


def main() -> None:
    comps, nets = parse_netlist(NETLIST_PATH)

    board = pcbnew.CreateEmptyBoard()
    board.SetCopperLayerCount(COPPER_LAYERS)
    apply_stackup(board)
    add_board_outline(board)

    net_objs: Dict[str, "pcbnew.NETINFO_ITEM"] = {}
    for name in nets:
        n = pcbnew.NETINFO_ITEM(board, name)
        board.Add(n)
        net_objs[name] = n

    missing_placement = [r for r in comps if r not in PLACEMENT]
    if missing_placement:
        raise SystemExit(f"No placement coordinates for: {missing_placement}")
    stale_placement = [r for r in PLACEMENT if r not in comps]
    if stale_placement:
        raise SystemExit(f"PLACEMENT has coordinates for parts not in the netlist: {stale_placement}")

    # Guard against this dict drifting out of sync with the schematic's
    # refdes assignment -- see the comment above PLACEMENT for the bug this
    # exists to catch.
    mismatched = [
        f"{ref}: PLACEMENT expects {PLACEMENT[ref][3]!r}, netlist has {info.value!r}"
        for ref, info in sorted(comps.items())
        if PLACEMENT[ref][3] != info.value
    ]
    if mismatched:
        raise SystemExit("PLACEMENT/schematic refdes mismatch:\n  " + "\n  ".join(mismatched))

    # ref+pin -> net name, built from the parsed netlist for pad assignment
    pin_net: Dict[Tuple[str, str], str] = {}
    for name, nodes in nets.items():
        for ref, pin in nodes:
            pin_net[(ref, pin)] = name

    def courtyard_center_mm(fp: "pcbnew.FOOTPRINT") -> Tuple[float, float]:
        xs, ys = [], []
        for item in fp.GraphicalItems():
            if item.GetLayerName() in ("F.Courtyard", "B.Courtyard"):
                bb = item.GetBoundingBox()
                xs += [bb.GetLeft(), bb.GetRight()]
                ys += [bb.GetTop(), bb.GetBottom()]
        if not xs:
            pos = fp.GetPosition()
            return pcbnew.ToMM(pos.x), pcbnew.ToMM(pos.y)
        return pcbnew.ToMM((min(xs) + max(xs)) / 2), pcbnew.ToMM((min(ys) + max(ys)) / 2)

    unmatched_pads = []
    for ref, info in sorted(comps.items()):
        lib_name, fp_name = info.footprint.split(":", 1)
        if lib_name in LOCAL_FOOTPRINT_LIBS:
            lib_path = LOCAL_FOOTPRINT_LIBS[lib_name]
        else:
            lib_path = f"{FOOTPRINT_DIR}/{lib_name}.pretty"
        fp = pcbnew.FootprintLoad(lib_path, fp_name)
        if fp is None:
            raise SystemExit(f"Footprint not found: {info.footprint} (ref {ref})")
        x, y, rot, _expected_value = PLACEMENT[ref]
        fp.SetFPID(pcbnew.LIB_ID(lib_name, fp_name))
        fp.SetReference(ref)
        fp.SetValue(info.value)
        # PLACEMENT coordinates mean "courtyard center" -- but a footprint's
        # anchor (what SetPosition moves) is often NOT its courtyard center
        # (e.g. pin headers are anchored at pin 1, not the row's midpoint;
        # the SMA edge-mount connector's body is anchored off to one side).
        # Place naively first, measure the real courtyard center that
        # results, then correct the anchor by the difference -- exact
        # regardless of footprint asymmetry or rotation, and avoids having
        # to hand-derive each footprint's per-rotation offset.
        fp.SetPosition(pcbnew.VECTOR2I(mm(x), mm(y)))
        fp.SetOrientationDegrees(rot)
        cx, cy = courtyard_center_mm(fp)
        fp.SetPosition(pcbnew.VECTOR2I(mm(x + (x - cx)), mm(y + (y - cy))))
        board.Add(fp)
        for pad in fp.Pads():
            key = (ref, pad.GetNumber())
            net_name = pin_net.get(key)
            if net_name is None:
                unmatched_pads.append(key)
                continue
            pad.SetNet(net_objs[net_name])

    for ref, x, y in MOUNTING_HOLES:
        hole = pcbnew.FootprintLoad(f"{FOOTPRINT_DIR}/MountingHole.pretty", "MountingHole_3.2mm_M3")
        hole.SetFPID(pcbnew.LIB_ID("MountingHole", "MountingHole_3.2mm_M3"))
        hole.SetReference(ref)
        hole.SetValue("M3 plastic")
        hole.SetAttributes(pcbnew.FP_BOARD_ONLY | pcbnew.FP_EXCLUDE_FROM_POS_FILES | pcbnew.FP_EXCLUDE_FROM_BOM)
        hole.SetPosition(pcbnew.VECTOR2I(mm(x), mm(y)))
        board.Add(hole)

    if unmatched_pads:
        # Expected for J1 and J5, whose real footprints carry shield tabs and
        # mechanical/detect pads with no counterpart in the schematic symbol,
        # and for U9's 14 genuinely NC pads. Print rather than fail so the
        # rest of the board still gets a full ratsnest.
        print(f"Note: {len(unmatched_pads)} pads had no matching net (see comment above): {unmatched_pads}")

    check_courtyard_overlaps(board)
    check_on_board(board)
    check_isolation_barrier(board)
    thermal = add_thermal_vias(board, net_objs["GND"])
    add_fixed_tracks(board, net_objs)
    hidden = add_silkscreen(board)
    if hidden:
        print(f"no room to print {len(hidden)} designators; they are on the assembly drawing: {' '.join(hidden)}")
    # After placement, because the antenna keepout's geometry comes from U2.
    keepouts = add_keepout_zones(board)
    fanout = add_power_fanout(board, net_objs)
    escape = add_escape_areas(board)
    escape_netclass = {"Escape": (ESCAPE_WIDTH, 0.2, escape_nets(board))}


    out_path = "../plc-board.kicad_pcb"
    board.Save(out_path)
    print(f"wrote {out_path} ({len(comps)} components, {len(nets)} nets, {thermal} thermal vias, {keepouts} keepout zones, {fanout} power fanouts, {escape} escape areas)")

    write_project_netclasses(escape_netclass)
    write_escape_rules()


if __name__ == "__main__":
    import sys

    # Two-stage by design: `build_pcb.py` places parts and writes the
    # netclasses, then the board goes out to Freerouting, then `--pour` adds
    # the ground plane on top of the finished copper. See pour_ground() for
    # why the pour cannot come first, and README.md for the full command
    # sequence.
    if "--pour" in sys.argv:
        pour_ground("../plc-board.kicad_pcb")
    else:
        main()
