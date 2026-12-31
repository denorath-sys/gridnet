"""Build hardware/pcb/main-board/main-board.kicad_pcb -- component
PLACEMENT, ground pours and design rules (no copper routing; that is
Freerouting's job, see this directory's README.md).

Reads the netlist exported from main-board.kicad_sch (ref -> footprint,
and net -> [(ref, pin), ...]) and uses it to place each footprint's pads on
the right net, so the board opens in KiCad with a full ratsnest ready for
routing. Placement coordinates are hand-picked below, grouped by
subsystem (power tree, MCU, memory, wireless, audio/keyboard, edge
connectors), within the 100x80mm outline from hardware/bom.md's Board 2
line.

This script also writes ../main-board.kicad_pro's net_settings section
(NETCLASSES below -- KiCad 7+ keeps netclasses in the project file, not the
board file), so the widths are in place *before* the board is handed to the
autorouter rather than being retrofitted onto finished copper.

Regenerate the netlist this script reads with:
    kicad-cli sch export netlist ../main-board.kicad_sch --format kicadsexpr -o /tmp/main-board.net
"""

from __future__ import annotations

import math
import json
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
NETLIST_PATH = "/tmp/main-board.net"
PROJECT_PATH = "../main-board.kicad_pro"
BOARD_W = 100.0
BOARD_H = 80.0

# ---------------------------------------------------------------------- #
# Trace widths.
#
# Sizing is IPC-2221's external-layer curve at 1oz (35um) copper and a 10 deg C
# rise, which for these widths gives roughly:
#     0.2mm -> 0.74A     0.4mm -> 1.23A
#     0.8mm -> 2.03A     1.2mm -> 2.7A
#
# - Battery, VSYS and the boost converter's switching node. The board draws up
#   to 455mA at 5V (docs/firmware-arch.md), some 0.8A from the battery when it
#   is low, and up to 1.8A come from the cable. All that flows in POWER_TRACKS
#   below, 1.2mm wide and more, which the router does not touch. The class
#   Power_Batt is only for what branches off to a resistor or a capacitor.
# - +5V rail and VBUS. The 455mA of the system plus the amplifier's ~500mA peak
#   into 1W/8ohm, so ~1A design maximum; 0.4mm carries 1.23A. VBUS from the
#   socket to the charger is in POWER_TRACKS, too.
#
# GND deliberately has NO class of its own, and the two 3V3 rails get no more
# than 0.3mm:
#
# - GND's current is carried by the copper pours (see pour_ground), not by the
#   traces; widening the traces would buy nothing the plane does not already
#   provide.
# - +3V3_MCU carries ~150mA (MCU, flash, SRAM, RTC, microSD and the two
#   logic-level headers) and +3V3_RF peaks near 350mA on ESP32-C3 transmit,
#   both comfortably inside 0.2mm's 0.74A.
#
# A first cut of this table gave all three 0.4mm anyway "for margin", and
# Freerouting could not route any of them: U5 is an LQFP-48 on a 0.5mm pitch,
# and a 0.4mm trace leaving a 0.3mm pad there comes within 0.15mm of the
# neighbouring pad, under the 0.2mm clearance rule. The MCU's own GND and
# 3V3 pins were the failures both times. Wider is not automatically safer --
# it has to fit the escape geometry at both ends.
# ---------------------------------------------------------------------- #
NETCLASSES: Dict[str, Tuple[float, List[str]]] = {
    "Power_Batt": (0.3, ["/VBATT", "/VSYS", "/BOOST_SW"]),
    "Power_5V": (0.4, ["+5V", "VBUS"]),
    "Power_3V3": (0.3, ["/+3V3_MCU", "/+3V3_RF"]),
}

# Reference-designator text nudges, in mm relative to where the footprint puts
# it by default. Only for the few that land on a neighbour's silkscreen or on
# exposed copper in this layout -- both are DRC warnings, and both mean the
# designator is unreadable on the finished board, which is the whole point of
# printing it.
REFERENCE_OFFSETS: Dict[str, Tuple[float, float]] = {
    "C6": (0.0, -2.86),  # above the part: it is turned round, and R15 is below
}

# Where a designator has to stand (mm on the board). In these rows of parts the nearest free
# place would be beside the wrong one.
REFERENCE_PLACES: Dict[str, Tuple[float, float]] = {
    "C31": (66.9, 9.9),
    "C30": (66.9, 11.8),
    "C3": (67.0, 13.7),
    "R24": (72.9, 4.0),
    "R16": (72.7, 8.1),
    "R39": (76.2, 11.4),
}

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


def write_project_netclasses() -> None:
    """Write NETCLASSES into ../main-board.kicad_pro.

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
    for name, (width, nets) in NETCLASSES.items():
        cls = dict(default)
        cls.update(name=name, track_width=width, priority=len(classes))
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
    print(f"wrote {PROJECT_PATH} ({len(NETCLASSES)} netclasses, {len(patterns)} net assignments)")


def add_gnd_zones(board: "pcbnew.BOARD", gnd_net: "pcbnew.NETINFO_ITEM") -> None:
    """Fill both copper layers with a GND pour, inset from the board edge.

    Two things this buys beyond tidiness: a low-impedance return path under
    the SPI/I2C buses and the RF module (the board previously had none -- every
    ground connection was an ordinary routed trace), and the copper the
    ESP32-C3-MINI-1U's thermal pad is supposed to dump heat into, per
    Espressif's hardware design guidelines.
    """
    for layer in (pcbnew.F_Cu, pcbnew.B_Cu):
        zone = pcbnew.ZONE(board)
        zone.SetLayer(layer)
        zone.SetNet(gnd_net)
        zone.SetIsFilled(False)  # see fill_zones() -- the fill is a later step
        # Solid pad connections rather than thermal reliefs. Thermal spokes
        # were tried first and left 11 pads "starved" (fewer than the two
        # spokes KiCad requires): on 0603 pads with a trace already attached
        # there is not enough pad perimeter left for a second spoke. Solid
        # copper costs some hand-soldering convenience on the ground pins and
        # buys a lower-impedance return everywhere, which is the point of the
        # pour -- this board is reflow-assembled, so that is the right trade.
        zone.SetPadConnection(pcbnew.ZONE_CONNECTION_FULL)
        # Drop copper islands that end up connected to nothing, rather than
        # leaving them floating for DRC to report as unconnected GND.
        zone.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
        # Clearance matches the board rule rather than exceeding it, so the
        # pour can reach between fine-pitch escape traces instead of stopping
        # short of them and stranding copper.
        zone.SetLocalClearance(mm(0.2))
        zone.SetMinThickness(mm(0.2))
        outline = zone.Outline()
        outline.NewOutline()
        for x, y in (
            (ZONE_INSET, ZONE_INSET),
            (BOARD_W - ZONE_INSET, ZONE_INSET),
            (BOARD_W - ZONE_INSET, BOARD_H - ZONE_INSET),
            (ZONE_INSET, BOARD_H - ZONE_INSET),
        ):
            outline.Append(mm(x), mm(y))
        board.Add(zone)


def make_via(board: "pcbnew.BOARD", net: "pcbnew.NETINFO_ITEM", x_nm: int, y_nm: int) -> "pcbnew.PCB_VIA":
    via = pcbnew.PCB_VIA(board)
    via.SetPosition(pcbnew.VECTOR2I(x_nm, y_nm))
    # SetFrontWidth, not the layer-less SetWidth: KiCad 9's padstack model wants
    # a layer, and the one-argument overload trips an assertion per via.
    via.SetFrontWidth(mm(VIA_DIAMETER))
    via.SetDrill(mm(VIA_DRILL))
    via.SetNet(net)
    via.SetLayerPair(pcbnew.F_Cu, pcbnew.B_Cu)
    board.Add(via)
    return via


def add_thermal_vias(board: "pcbnew.BOARD", gnd_net: "pcbnew.NETINFO_ITEM") -> int:
    """Drop vias through the thermal pads of U9 and U1.

    Espressif's hardware design guidelines want the ESP32-C3-MINI-1U's thermal
    pad tied down into the ground plane; pin 49 is the 3x3 array of pads that
    do it. These go in at PLACEMENT time, not with the rest of the stitching
    after routing, because the router has to know they are there: given the
    space, Freerouting will happily run B.Cu traces straight under the module,
    and vias added afterwards land on top of them (/AUDIO_SHDN and /KBL_DRAIN
    both got shorted this way before the ordering was fixed).
    """
    esp = board.FindFootprintByReference("U9")
    if esp is None:
        raise SystemExit("U9 (ESP32-C3-MINI-1U) not placed -- cannot add thermal vias")
    count = 0
    for pad in esp.Pads():
        if pad.GetNumber() == "49":
            pos = pad.GetPosition()
            make_via(board, gnd_net, pos.x, pos.y)
            count += 1
    if count == 0:
        raise SystemExit("U9 has no pad 49 -- thermal-pad array missing from the footprint")

    # U1 charges linearly: up to some 1.5W come out through the pad under it.
    charger = board.FindFootprintByReference("U1")
    pads = [pad for pad in charger.Pads() if pad.GetNumber() == "21"]
    if not pads:
        raise SystemExit("U1 has no pad 21 -- the MCP73871 would have no way to lose heat")
    pos = max(pads, key=lambda pad: pad.GetBoundingBox().GetArea()).GetPosition()
    for dx in (-0.8, 0.0, 0.8):
        for dy in (-0.8, 0.0, 0.8):
            make_via(board, gnd_net, pos.x + mm(dx), pos.y + mm(dy))
            count += 1
    return count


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
    xs = [margin + i * STITCH_PITCH for i in range(int((BOARD_W - 2 * margin) // STITCH_PITCH) + 1)]
    ys = [margin + i * STITCH_PITCH for i in range(int((BOARD_H - 2 * margin) // STITCH_PITCH) + 1)]
    for x in xs + [BOARD_W - margin]:
        for y in ys + [BOARD_H - margin]:
            pt = pcbnew.VECTOR2I(mm(x), mm(y))
            if any(bb.Contains(pt) for bb in keepouts):
                continue
            if not clear_of_copper(pt, clear):
                continue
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
    if any(not zone.GetIsRuleArea() for zone in board.Zones()):
        raise SystemExit("board already has zones -- regenerate it with build_pcb.py first")

    add_gnd_zones(board, gnd)
    routed = {v.m_Uuid.AsString() for v in board.GetTracks()}
    stitches = add_stitching_vias(board, gnd)
    stitched = {v.m_Uuid.AsString() for v in board.GetTracks()} - routed
    board.BuildConnectivity()
    if not pcbnew.ZONE_FILLER(board).Fill(board.Zones()):
        raise SystemExit("zone fill failed")
    # A stitching via in a pocket that the pour does not fill holds nothing together.
    filled = [z for z in board.Zones() if not z.GetIsRuleArea()]
    for via in [v for v in board.GetTracks() if v.m_Uuid.AsString() in stitched]:
        if not any(z.HitTestFilledArea(z.GetLayer(), via.GetPosition()) for z in filled):
            board.Remove(via)
            stitches -= 1
    board.Save(board_path)
    areas = ", ".join(
        f"{board.GetLayerName(z.GetLayer())} {z.GetFilledArea() / 1e12:.0f}mm2" for z in board.Zones() if not z.GetIsRuleArea()
    )
    print(f"poured GND: {areas}, {stitches} stitching vias")


def place_reference_texts(board: "pcbnew.BOARD") -> List[str]:
    """Move designators that would print over a pad, a part or each other.

    Only the ones in the way are moved, to the nearest free place around their
    part. Returns the designators for which there was none.
    """
    def rect(item, grow: float) -> Tuple[int, int, int, int]:
        box = item.GetBoundingBox()
        g = mm(grow)
        return box.GetLeft() - g, box.GetTop() - g, box.GetRight() + g, box.GetBottom() + g

    def hits(a, b) -> bool:
        return a[0] < b[2] and a[2] > b[0] and a[1] < b[3] and a[3] > b[1]

    fixed = []
    for fp in board.GetFootprints():
        fixed += [rect(pad, 0.1) for pad in fp.Pads()]
        fixed += [rect(g, 0.1) for g in fp.GraphicalItems() if g.GetLayer() == pcbnew.F_SilkS]
    bodies = {ref: (box.GetLeft(), box.GetTop(), box.GetRight(), box.GetBottom())
              for ref, box in courtyard_boxes(board)}
    texts = {fp.GetReference(): rect(fp.Reference(), 0.05) for fp in board.GetFootprints()}
    edge = (mm(0.6), mm(0.6), mm(BOARD_W - 0.6), mm(BOARD_H - 0.6))

    def free(ref: str, box) -> bool:
        if box[0] < edge[0] or box[1] < edge[1] or box[2] > edge[2] or box[3] > edge[3]:
            return False
        return (not any(hits(box, f) for f in fixed)
                and not any(hits(box, b) for other, b in bodies.items() if other != ref)
                and not any(hits(box, t) for other, t in texts.items() if other != ref))

    stuck = []
    for fp in sorted(board.GetFootprints(), key=lambda f: f.GetReference()):
        ref = fp.GetReference()
        text = fp.Reference()
        if free(ref, texts[ref]):
            continue
        home, home_angle = text.GetPosition(), text.GetTextAngleDegrees()
        text.SetTextAngleDegrees(0)
        level = rect(text, 0.05)
        half_w, half_h = (level[2] - level[0]) // 2, (level[3] - level[1]) // 2
        body = fp.GetBoundingBox(False)
        centre = body.GetCenter()
        best = None
        steps = range(-40, 41)
        for upright in (False, True):
            w, h = (half_h, half_w) if upright else (half_w, half_h)
            for ix in steps:
                for iy in steps:
                    x, y = centre.x + mm(ix * 0.25), centre.y + mm(iy * 0.25)
                    distance = math.hypot(ix, iy) + (4 if upright else 0)
                    if best and distance >= best[0]:
                        continue
                    box = (x - w, y - h, x + w, y + h)
                    if free(ref, box):
                        best = (distance, x, y, upright, box)
        if best is None:
            stuck.append(ref)
            text.SetTextAngleDegrees(home_angle)
            text.SetPosition(home)
            continue
        _, x, y, upright, box = best
        text.SetTextAngleDegrees(90 if upright else 0)
        text.SetPosition(pcbnew.VECTOR2I(x, y))
        texts[ref] = box
    return stuck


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


def check_openings(board: "pcbnew.BOARD") -> None:
    """Fail unless a plug, a card and a finger can get in from the left edge.

    Which side of a footprint is the opening is not in its data, and DRC cannot know. Both
    connectors stood the wrong way round for seven revisions. So: the pads a plug must not
    meet are at the far side, or for J5, whose tails are at the mouth, at the near side.
    """
    def pads(ref, names):
        found = [p.GetPosition().x / 1e6 for p in board.FindFootprintByReference(ref).Pads() if p.GetNumber() in names]
        return sum(found) / len(found)

    def left(ref):
        return min(i.GetBoundingBox().GetLeft() for i in board.FindFootprintByReference(ref).GraphicalItems()
                   if i.GetLayerName() == "F.Fab") / 1e6

    faults = []
    if not (pads("J1", ("A6", "B6")) > pads("J1", ("S1",)) and -0.7 < left("J1") < 0.7):
        faults.append("J1's mouth is not at the left edge")
    if not (pads("J5", tuple("12345678")) < pads("J5", ("11",)) and -4.7 < left("J5") < -3.0):
        faults.append("J5's mouth is not at the left edge")
    if not (pads("SW1", ("1", "2")) < pads("SW1", ("",)) and -1.6 < left("SW1") < -0.5):
        faults.append("SW1's button is not at the left edge")
    if faults:
        raise SystemExit("; ".join(faults))


# Manufacturing constraints. The stackup this board has always assumed --
# 1.6mm FR-4, two layers, 1oz outer copper -- was written down in this
# directory's README and nowhere else, and the IPC-2221 trace-width table
# depends on the copper weight.
#
# It was worse than undocumented. KiCad's minimums were left at their
# defaults, which are zero: m_TrackMinWidth and m_MinClearance both read back
# as 0.0mm on the finished board, so DRC was enforcing no process limit at
# all. A 0.05mm trace would have passed every check this project runs.
#
# The numbers below are what the board already uses -- 0.2mm track, 0.2mm
# clearance, 0.6mm vias on 0.3mm drills -- promoted from convention to rule.
# That is deliberately not a claim about any fab's capability: it makes DRC
# catch anything that drifts *below* what the design was drawn to, which is
# the failure that would otherwise reach fabrication unseen. Confirming these
# against the chosen manufacturer's process is a separate step, listed in the
# README.
STACKUP = {
    "thickness_mm": 1.6,
    "copper_weight_oz": 1,
    "min_track_mm": 0.2,
    "min_clearance_mm": 0.2,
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
# Board is 100x80mm (hardware/bom.md, Board 2 -- Main Board). Layout groups
# by subsystem, edge connectors facing outward for case cutouts:
#   - left edge: everything reached from outside -- power button, USB-C, microSD, and the
#     two lights. The case has its openings there (hardware/case/terminal)
#   - bottom edge: display / keyboard-controller / keyboard-backlight headers
#   - bottom edge: speaker header
#   - center: MCU with crystal/reset/boot/JTAG around it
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
MOUNTING_HOLES = (("H1", 3.6, 3.6), ("H2", 96.4, 3.6), ("H3", 3.6, 76.4), ("H4", 96.4, 76.4))

PLACEMENT: Dict[str, Tuple[float, float, float, str]] = {
    # --- Power tree (left column, x=2-32) ---
    # The cable's current comes from below (J1), the cell's from the upper right (J2). U1
    # stands between them, U2 and its inductor above it. The tracks that carry more than
    # an ampere here are drawn by POWER_TRACKS, not by the router.
    "U1": (16.5, 21.5, 0, "MCP73871-2CC"),   # charger and power path
    "C10": (16.75, 16.6, 90, "4.7uF"),       # U1 IN
    "C37": (12.3, 19.2, 180, "4.7uF"),       # U1 OUT
    "C11": (21.4, 20.6, 0, "4.7uF"),         # U1 VBAT
    "R3": (21.4, 22.2, 0, "1k"),             # U1 PROG1, the charging current
    "R14": (21.4, 23.8, 0, "5.1k"),          # U1 PROG3, the end of the charge
    "R26": (11.4, 21.0, 0, "270k"),        # U1 VPCC, from VBUS
    "R27": (11.4, 22.6, 180, "100k"),        # U1 VPCC
    "R25": (12.4, 25.0, 180, "10k"),         # U1 THERM
    "R5": (15.6, 27.2, 0, "1k"),             # D2 resistor
    "D2": (1.6, 9.5, 90, "LED (green)"),     # full, at the edge: seen through the case
    "U2": (17.0, 7.0, 0, "TPS61023"),        # 5V boost
    "L1": (22.3, 9.2, 270, "1uH"),           # its inductor
    "C9": (15.0, 9.2, 180, "22uF"),         # U2 VIN
    "C5": (19.6, 4.4, 0, "22uF"),            # U2 VOUT
    "C7": (15.9, 2.2, 180, "22uF"),            # U2 VOUT
    "C8": (19.6, 2.2, 0, "22uF"),            # U2 VOUT
    "C4": (14.2, 4.05, 0, "220pF"),         # U2 FB, from VOUT
    "R28": (14.2, 5.65, 0, "750k"),         # U2 FB, from VOUT
    "R29": (13.6, 7.2, 180, "100k"),         # U2 FB
    "C35": (10.2, 11.5, 180, "100nF"),        # U2 EN
    "R31": (10.2, 8.7, 180, "100k"),         # U2 EN
    "R30": (10.2, 5.9, 180, "270k"),         # U2 EN, from 5V
    "R34": (10.2, 3.1, 180, "10k"),         # U2 EN, to the MCU
    "D3": (10.4, 14.2, 0, "1N4148W"),        # power key to EN
    "R17": (10.4, 17.0, 180, "1k"),          # power key, from VSYS
    "R32": (24.6, 20.9, 0, "10k"),           # power key pull-down
    "R33": (24.6, 18.4, 0, "10k"),           # power key to the MCU
    # 270, and right at the edge. Through REV 1.0 of this board it was turned by 90
    # and stood 9mm inside, so its mouth looked at U11 and no plug could reach it.
    "J1": (4.7, 30.6, 270, "USB-C"),        # USB-C, left edge
    # CC pull-downs, clear of the connector's fan-out band. They used to sit
    # at y=30.6, i.e. directly east of J1 between the D+ and D- pad rows, and
    # /CC1's diagonal run to R1 closed the only gap the D- pair had to cross
    # in: Freerouting could route pad A7 and not B7, and reported the net
    # finished anyway. R2 now sits above the band and R1 below it, matching
    # which side of the connector each one's pad is on.
    "R2": (20.5, 27.0, 0, "5.1k"),           # CC2 (J1 pad B5, y=28.85)
    "R1": (20.5, 34.0, 0, "5.1k"),           # CC1 (J1 pad A5, y=31.85)
    "D1": (1.6, 22.35, 90, "LED (amber)"),    # CHG_STAT LED, at the edge: seen through the case
    "R4": (19.25, 37.4, 0, "1k"),            # CHG_STAT LED resistor
    "U3": (11.82, 43.27, 0, "LDL1117S33"),  # LDL1117 MCU rail
    "U4": (22.18, 43.27, 0, "LDL1117S33"),  # LDL1117 RF rail
    # The card goes in from the side where the pads 1-8 are, so that side is at the
    # edge. It used to be on the right, with that side towards the middle: U8 and four
    # small parts stood where the card has to pass.
    "J5": (6.7, 62.0, 90, "MICROSD"),        # microSD, left edge

    # --- MCU cluster (center column, x=34-62) ---
    "SW1": (4.0, 16.0, 90, "PWR_KEY"),       # PWR_KEY button, pressed from the left edge
    "J2": (33.5, 6.0, 0, "BATTERY_1S"),  # battery, beside U2's BAT capacitors
    "R7": (45.46, 5.07, 0, "10k"),           # BOOT0 pull-down
    "J3": (50.26, 5.07, 0, "BOOT0_OVERRIDE_JUMPER"),  # BOOT0 override jumper
    "R8": (45.46, 15.25, 0, "10k"),          # BOOT1 pull-down
    "J4": (56.0, 12.5, 0, "JTAG_DEBUG"),     # JTAG debug header
    "R6": (42.48, 26.12, 0, "10k"),          # NRST pull-up
    "SW2": (50.25, 26.12, 0, "RESET"),       # RESET button
    "Y1": (43.49, 34.28, 0, "8MHz"),         # crystal, right next to the MCU
    "C1": (35, 34.25, 180, "30pF"),          # crystal load cap, at the OSC_IN end
    "C2": (52, 34.25, 0, "30pF"),            # crystal load cap, at the OSC_OUT end
    "U5": (48.0, 43.83, 0, "GD32VF103CBT6"),  # GD32VF103CBT6 MCU

    # --- Memory + wireless + audio (right column, x=64-96) ---
    "Q1": (68.42, 7.22, 0, "BSS138"),        # keyboard-backlight FET
    # The amplifier: inputs on its left, outputs on its right, towards the speaker.
    "U10": (78.5, 7.5, 0, "PAM8302AAD"),
    "C28": (83.3, 7.5, 90, "1uF"),           # U10 VDD
    "C32": (78.5, 2.6, 0, "22uF"),           # U10
    "C31": (70.0, 9.8, 0, "100nF"),          # audio into R16
    "R16": (73.2, 9.8, 0, "51k"),            # U10 IN+, sets the gain
    "C30": (70.0, 11.4, 180, "100nF"),       # ground into R39
    "R39": (73.2, 11.4, 0, "51k"),           # U10 IN-, like R16
    "R13": (74.5, 13.2, 180, "1k"),          # audio PWM-to-analog filter resistor
    "C3": (70.0, 13.2, 180, "100nF"),        # audio PWM-to-analog filter cap
    "R24": (72.9, 5.6, 180, "100k"),         # U10 shutdown pull-down
    "FB1": (85.8, 5.6, 0, "600R 1.3A"),      # to the speaker
    "FB2": (85.8, 9.4, 0, "600R 1.3A"),
    "C38": (88.2, 4.0, 90, "220pF"),
    "C39": (88.2, 11.0, 270, "220pF"),
    "J12": (90.8, 7.22, 0, "SPEAKER_1W_8OHM"),  # speaker header
    "U9": (69.14, 22.73, 0, "ESP32-C3-MINI-1U"),  # ESP32-C3-MINI-1U module
    "R11": (81.91, 22.73, 0, "10k"),         # EN pull-up
    "R12": (86.42, 22.73, 0, "10k"),         # IO9/BOOT pull-up
    # Beside U9's EN pad (8), so that the long run to the MCU is on the far side
    # of R15 and noise on it does not reach EN.
    "C6": (60.75, 24.0, 180, "1uF"),         # EN delay
    "R15": (60.75, 26.75, 0, "1k"),          # MCU's reset line to EN
    # No antenna connector is placed. J7 (U.FL) and J8 (edge-mount SMA) used to
    # sit at (80, 35.53) and (94, 22.73); the ESP32-C3-MINI-1U's radio never
    # reaches board copper, so neither had anything to carry -- see README.md.
    "U6": (75.52, 42.48, 0, "W25Q64JVSSIQ"),  # W25Q64 flash
    "U7": (85.42, 42.48, 0, "23LC1024"),     # 23LC1024 SRAM
    "U8": (63.0, 54.0, 0, "DS3231M"),        # DS3231M RTC
    "R9": (61.0, 62.5, 0, "4.7k"),         # I2C pull-up SCL
    "R10": (65.5, 62.5, 0, "4.7k"),        # I2C pull-up SDA
    "J6": (84.7, 60.4, 0, "CR2032_HOLDER"),  # the clock's cell; needs 27.5 x 24.5mm

    # --- Supply capacitors, and the few parts that came with them ---
    # Each at the free spot nearest to the pin named, found by script from the
    # parts' real courtyards. 0.7mm stays free around U5 for its fan-out.
    "C12": (5.5, 45.5, 180, "10uF"),          # U3 input
    "C13": (20, 48.25, 0, "10uF"),            # U4 input
    "C16": (40.5, 39.75, 180, "100nF"),       # U5 pins 48 and 1
    "C17": (40.5, 45, 180, "100nF"),          # U5 pin 9, VDDA
    "C18": (50.75, 51.25, 270, "100nF"),      # U5 pin 24
    "C19": (55.5, 41, 0, "100nF"),            # U5 pin 36
    "C20": (49, 51.25, 270, "4.7uF"),         # U5
    "C21": (60.25, 19, 180, "10uF"),          # U9
    "C22": (60.5, 21, 180, "100nF"),          # U9
    "C23": (79, 37.75, 90, "100nF"),          # U6
    "C24": (88, 38, 90, "100nF"),             # U7
    "C25": (54.6, 50.5, 270, "100nF"),        # U8
    "C26": (16.0, 59.5, 0, "10uF"),       # J5
    "C33": (17.25, 76.5, 180, "10uF"),        # J9

    # --- Levels at start-up, reset filter, USB protection ---
    "C34": (40.5, 43.25, 180, "100nF"),       # U5 reset pin
    "R18": (57.5, 23, 180, "10k"),            # U9 IO2 pull-up
    "R19": (72.25, 31, 270, "10k"),           # U9 IO8 pull-up
    "R20": (72, 37.75, 90, "10k"),            # U6 chip select pull-up
    "R21": (83, 38, 90, "10k"),               # U7 chip select pull-up
    "C14": (10.5, 37.75, 180, "22uF"),        # U3 output
    "C15": (28.5, 43.25, 0, "22uF"),          # U4 output
    "C36": (40.5, 47.0, 180, "100nF"),        # U5 pin 13, the cell's voltage
    "R35": (30.0, 10.4, 0, "200k"),           # cell's voltage to the MCU
    "R36": (30.0, 12.0, 0, "200k"),
    "R37": (24.0, 25.6, 0, "200k"),           # cable's voltage to the MCU
    "R38": (27.4, 25.6, 0, "200k"),
    "R22": (16.0, 62.5, 0, "10k"),           # J5 chip select pull-up
    "R23": (67.5, 3.75, 90, "100k"),          # Q1 gate pull-down
    "U11": (24.5, 30.6, 0, "USBLC6-2SC6"),    # USB static protection, beside J1

    # --- Top-edge headers (display / keyboard controller / kbd backlight) ---
    "J9": (30, 76.5, 90, "RA8875_DISPLAY_MODULE"),   # display header, top edge
    "J10": (50, 76.5, 90, "KEYBOARD"),    # keyboard-controller header
    "J11": (77, 76.5, 90, "KEYBOARD_BACKLIGHT_LEDS"),  # keyboard-backlight header
}


# Copper that carries more than an ampere, or that a switching converter needs short. Drawn
# here and locked: the router does the rest, and its tracks join these. Widths by the table
# at the top. (net, layer, width, points)
F, B = pcbnew.F_Cu, pcbnew.B_Cu
POWER_TRACKS = [
    # from the USB socket under the board to U1, up to 1.8A
    ("VBUS", F, 0.6, [(8.19, 28.15), (11.4, 28.15)]),
    ("VBUS", F, 0.6, [(11.4, 28.15), (11.4, 27.2)]),
    ("VBUS", B, 1.6, [(11.2, 27.7), (11.2, 19.3), (13.1, 17.4), (18.8, 17.4)]),
    ("VBUS", F, 0.9, [(16.75, 17.4), (19.0, 17.4)]),
    ("VBUS", F, 0.3, [(16.0, 19.56), (16.0, 18.7), (16.5, 18.2), (16.5, 17.4)]),
    ("VBUS", F, 0.3, [(16.5, 19.56), (16.5, 17.4)]),
    ("VBUS", F, 0.3, [(17.0, 19.56), (17.0, 17.4)]),
    # U1's straps
    ("VBUS", F, 0.25, [(14.56, 21.5), (14.56, 22.0), (13.4, 22.0)]),
    ("VBUS", B, 0.4, [(13.4, 22.0), (11.2, 22.0)]),
    ("VBUS", F, 0.25, [(17.0, 23.44), (17.0, 25.0)]),
    ("VBUS", B, 0.4, [(17.0, 25.0), (11.2, 25.0)]),
    # U1 to the boost
    ("/VSYS", F, 0.25, [(14.56, 20.5), (13.9, 20.5), (13.2, 19.8), (13.2, 19.2)]),
    ("/VSYS", F, 0.25, [(15.5, 19.56), (15.5, 18.7)]),
    ("/VSYS", F, 0.3, [(15.5, 18.7), (14.5, 17.9)]),
    ("/VSYS", F, 1.2, [(13.4, 19.0), (14.2, 18.2), (14.2, 12.0), (22.3, 12.0)]),
    ("/VSYS", F, 1.2, [(15.95, 12.0), (15.95, 9.2)]),
    ("/VSYS", F, 0.3, [(16.29, 7.5), (16.29, 8.6)]),
    ("/BOOST_SW", F, 0.3, [(17.71, 7.0), (19.2, 7.0)]),
    ("/BOOST_SW", F, 1.2, [(19.2, 6.9), (21.8, 6.6)]),
    ("+5V", F, 0.3, [(17.71, 6.5), (17.71, 5.0), (18.3, 4.4)]),
    ("+5V", F, 1.2, [(18.65, 4.4), (18.65, 2.2), (16.85, 2.2)]),
    ("GND", F, 0.3, [(17.7, 7.5), (17.7, 8.7)]),
    ("GND", F, 0.6, [(17.7, 8.7), (18.7, 8.7)]),
    ("GND", F, 0.6, [(14.05, 9.2), (14.05, 10.5)]),
    ("GND", F, 0.6, [(20.55, 2.2), (20.55, 4.4)]),
    ("GND", F, 0.6, [(20.55, 3.3), (21.7, 3.3)]),
    # the amplifier to the speaker, 250kHz pulses, and its inputs away from them
    ("/AMP_OUT1", F, 0.4, [(80.98, 5.6), (85.0, 5.6)]),
    ("/AMP_OUT2", F, 0.4, [(80.98, 9.4), (85.0, 9.4)]),
    ("/SPK_1", F, 0.4, [(86.6, 5.6), (88.2, 5.6), (90.0, 5.95), (90.8, 5.95)]),
    ("/SPK_1", F, 0.4, [(88.2, 5.6), (88.2, 4.78)]),
    ("/SPK_2", F, 0.4, [(86.6, 9.4), (88.2, 9.4), (89.6, 8.48), (90.8, 8.48)]),
    ("/SPK_2", F, 0.4, [(88.2, 9.4), (88.2, 10.22)]),
    ("/AMP_IN_C", F, 0.2, [(70.78, 9.8), (72.4, 9.8)]),
    ("/AMP_REF_C", F, 0.2, [(70.78, 11.4), (72.4, 11.4)]),
    ("/AMP_IN+", F, 0.2, [(76.02, 8.13), (74.9, 8.13), (74.0, 9.03), (74.0, 9.8)]),
    ("/AMP_IN-", F, 0.2, [(76.02, 9.4), (76.02, 10.6), (75.22, 11.4), (74.0, 11.4)]),
    # the cell, through its socket and past the inductor
    ("/VBATT", F, 0.25, [(18.44, 20.5), (20.0, 20.5)]),
    ("/VBATT", F, 0.25, [(18.44, 21.0), (19.4, 21.0), (19.8, 20.6)]),
    ("/VBATT", F, 0.25, [(17.5, 19.56), (17.5, 18.95), (18.7, 18.95), (20.0, 20.25)]),
    ("/VBATT", F, 1.4, [(20.75, 20.5), (20.75, 17.0), (23.3, 14.4), (27.3, 14.4), (27.3, 8.6), (30.45, 5.45), (32.5, 5.45)]),
]
POWER_VIAS = [
    ("VBUS", 10.6, 28.15), ("VBUS", 11.6, 28.15), ("VBUS", 11.4, 27.2),
    ("VBUS", 18.0, 17.0), ("VBUS", 18.0, 17.9), ("VBUS", 18.95, 17.0), ("VBUS", 18.95, 17.9),
    ("VBUS", 13.4, 22.0), ("VBUS", 17.0, 25.0),
    ("GND", 17.7, 8.7), ("GND", 18.7, 8.7), ("GND", 14.05, 10.5), ("GND", 21.7, 3.3),
]


def add_power_tracks(board: "pcbnew.BOARD", nets: Dict[str, "pcbnew.NETINFO_ITEM"]) -> None:
    for net, layer, width, points in POWER_TRACKS:
        for start, end in zip(points, points[1:]):
            track = pcbnew.PCB_TRACK(board)
            track.SetStart(pcbnew.VECTOR2I_MM(*start))
            track.SetEnd(pcbnew.VECTOR2I_MM(*end))
            track.SetWidth(mm(width))
            track.SetLayer(layer)
            track.SetNet(nets[net])
            track.SetLocked(True)
            board.Add(track)
    for net, x, y in POWER_VIAS:
        make_via(board, nets[net], mm(x), mm(y)).SetLocked(True)


# Where the router may join the nets that POWER_TRACKS has already connected.
POWER_PORTS = {"VBUS": ("J1", "A4"), "/VSYS": ("C37", "1"), "/VBATT": ("J2", "1"), "+5V": ("C7", "1")}


def export_for_router(board_path: str, dsn_path: str) -> None:
    """Write the DSN with POWER_TRACKS as forbidden areas.

    Freerouting 2.2.4 does not get along with tracks that are there already: with these it
    hung before its first pass. So it sees only areas to keep out of. The pads they connect
    lose their nets for it, but for one per net, from which it goes on.
    """
    board = pcbnew.LoadBoard(board_path)
    done = [item for item in board.GetTracks() if item.IsLocked()]

    def joined(pad) -> bool:
        return any(item.GetNetCode() == pad.GetNetCode() and item.HitTest(pad.GetBoundingBox(), False)
                   and (item.Type() == pcbnew.PCB_VIA_T or pad.IsOnLayer(item.GetLayer())) for item in done)

    for fp in board.GetFootprints():
        for pad in fp.Pads():
            port = POWER_PORTS.get(pad.GetNetname())
            if pad.GetNetname() != "GND" or fp.GetReference() == "U2":
                if joined(pad) and port != (fp.GetReference(), pad.GetNumber()):
                    pad.SetNetCode(0)
    for item in done:
        area = pcbnew.ZONE(board)
        area.SetIsRuleArea(True)
        via = item.Type() == pcbnew.PCB_VIA_T
        layers = pcbnew.LSET.AllCuMask()
        if not via:
            layers = pcbnew.LSET()
            layers.AddLayer(item.GetLayer())
        area.SetLayerSet(layers)
        area.SetDoNotAllowTracks(True)
        area.SetDoNotAllowVias(True)
        area.SetDoNotAllowPads(False)
        area.SetDoNotAllowFootprints(False)
        area.SetDoNotAllowCopperPour(False)
        shape = pcbnew.SHAPE_POLY_SET()
        item.TransformShapeToPolygon(shape, pcbnew.F_Cu if via else item.GetLayer(), 0, mm(0.05), pcbnew.ERROR_OUTSIDE)
        area.SetOutline(shape)
        area.thisown = False
        shape.thisown = False
        board.Add(area)
        board.Remove(item)
    pcbnew.ExportSpecctraDSN(board, dsn_path)


def main() -> None:
    comps, nets = parse_netlist(NETLIST_PATH)

    board = pcbnew.CreateEmptyBoard()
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
        if ref in REFERENCE_OFFSETS:
            dx, dy = REFERENCE_OFFSETS[ref]
            text = fp.Reference()
            pos = text.GetPosition()
            text.SetPosition(pcbnew.VECTOR2I(pos.x + mm(dx), pos.y + mm(dy)))
        if ref in REFERENCE_PLACES:
            fp.Reference().SetTextAngleDegrees(0)
            fp.Reference().SetPosition(pcbnew.VECTOR2I_MM(*REFERENCE_PLACES[ref]))
        board.Add(fp)
        for pad in fp.Pads():
            key = (ref, pad.GetNumber())
            net_name = pin_net.get(key)
            if net_name is None:
                unmatched_pads.append(key)
                continue
            pad.SetNet(net_objs[net_name])

    if unmatched_pads:
        # Expected for J1 and J5, whose real footprints carry shield tabs and
        # mechanical/detect pads with no counterpart in the schematic symbol,
        # and for U9's 14 genuinely NC pads. Print rather than fail so the
        # rest of the board still gets a full ratsnest.
        print(f"Note: {len(unmatched_pads)} pads had no matching net (see comment above): {unmatched_pads}")

    # Battery cables are sold both ways round, so plus and minus stand beside J2
    for sign, x in (("+", 29.0), ("-", 38.1)):
        text = pcbnew.PCB_TEXT(board)
        text.SetText(sign)
        text.SetLayer(pcbnew.F_SilkS)
        text.SetTextSize(pcbnew.VECTOR2I_MM(1.6, 1.6))
        text.SetTextThickness(pcbnew.FromMM(0.3))
        text.SetPosition(pcbnew.VECTOR2I_MM(x, 7.0))
        board.Add(text)
    for ref, x, y in MOUNTING_HOLES:
        hole = pcbnew.FootprintLoad(f"{FOOTPRINT_DIR}/MountingHole.pretty", "MountingHole_3.2mm_M3")
        hole.SetFPID(pcbnew.LIB_ID("MountingHole", "MountingHole_3.2mm_M3"))
        hole.SetReference(ref)
        hole.SetValue("M3")
        hole.SetAttributes(pcbnew.FP_BOARD_ONLY | pcbnew.FP_EXCLUDE_FROM_POS_FILES | pcbnew.FP_EXCLUDE_FROM_BOM)
        hole.SetPosition(pcbnew.VECTOR2I(mm(x), mm(y)))
        board.Add(hole)

    # Freerouting does not know the distance copper keeps from the board's edge, and
    # some pads are close to it: without this it runs tracks round their outer ends.
    for left, top, right, bottom in ((0, 0, ZONE_INSET, BOARD_H), (BOARD_W - ZONE_INSET, 0, BOARD_W, BOARD_H),
                                     (0, 0, BOARD_W, ZONE_INSET), (0, BOARD_H - ZONE_INSET, BOARD_W, BOARD_H)):
        strip = pcbnew.ZONE(board)
        strip.SetIsRuleArea(True)
        strip.SetLayerSet(pcbnew.LSET.AllCuMask())
        strip.SetDoNotAllowTracks(True)
        strip.SetDoNotAllowVias(True)
        strip.SetDoNotAllowPads(False)
        strip.SetDoNotAllowFootprints(False)
        strip.SetDoNotAllowCopperPour(False)
        outline = strip.Outline()
        outline.NewOutline()
        for x, y in ((left, top), (right, top), (right, bottom), (left, bottom)):
            outline.Append(mm(x), mm(y))
        board.Add(strip)

    check_courtyard_overlaps(board)
    check_openings(board)
    thermal = add_thermal_vias(board, net_objs["GND"])
    add_power_tracks(board, net_objs)
    stuck = place_reference_texts(board)
    if stuck:
        print(f"No free place for the designators of {stuck}")

    out_path = "../main-board.kicad_pcb"
    board.Save(out_path)
    print(f"wrote {out_path} ({len(comps)} components, {len(nets)} nets, {thermal} thermal vias)")
    write_project_netclasses()


if __name__ == "__main__":
    import sys

    # Two-stage by design: `build_pcb.py` places parts and writes the
    # netclasses, then the board goes out to Freerouting, then `--pour` adds
    # the ground plane on top of the finished copper. See pour_ground() for
    # why the pour cannot come first, and README.md for the full command
    # sequence.
    if "--export" in sys.argv:
        export_for_router("../main-board.kicad_pcb", sys.argv[-1])
    elif "--pour" in sys.argv:
        pour_ground("../main-board.kicad_pcb")
    else:
        main()
