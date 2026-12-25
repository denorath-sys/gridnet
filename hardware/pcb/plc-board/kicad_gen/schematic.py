"""Programmatic KiCad 9 schematic builder.

build_schematic.py says which pin is on which net, layout.py where the parts
stand and how the lines run, and finish() refuses a drawing in which the two
disagree. What comes out is plain S-expression text, checked by KiCad's own
rules and by check_netlist.py after that.
"""

from __future__ import annotations

import re
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple

import pinmap
import sexp

SYSTEM_LIB_DIR = "/usr/share/kicad/symbols"
U = 1.27  # the step of all coordinates in a drawing, mm


def load_lib_text(lib_file: str) -> str:
    return open(f"{SYSTEM_LIB_DIR}/{lib_file}.kicad_sym", encoding="utf-8").read()


@dataclass
class SymbolSource:
    """Where a lib_id's block text comes from, cached after first read."""

    lib_file: Optional[str]  # None => our own project library text (passed in directly)
    text_cache: Dict[str, str] = field(default_factory=dict)


class Schematic:
    def __init__(self, title: str, project_lib_text: str, project_name: str = "main-board", rev: str = "") -> None:
        self.rev = rev
        self.title = title
        self.project_name = project_name
        self.project_lib_text = project_lib_text
        self.components: List["Component"] = []
        self.parts: Dict[str, "Component"] = {}
        self.intent: Dict[Tuple[str, str], str] = {}  # (ref, pin) -> net
        self.unused: set = set()  # (ref, pin)
        self.flagged: set = set()  # nets that need a PWR_FLAG
        self.wires: List[Tuple[Tuple[int, int], Tuple[int, int]]] = []
        self.labels: List[Tuple[Tuple[int, int], str, bool, bool]] = []
        self.junctions: List[Tuple[int, int]] = []
        self.no_connects: List[Tuple[int, int]] = []
        self.graphics: List[tuple] = []
        self._origin = (0, 0)
        self._lines: List[list] = []
        self._used_symbol_blocks: Dict[str, str] = {}  # lib_id -> block text
        self._virtual_counts: Dict[str, int] = {}  # #PWR/#FLG symbols stay auto-numbered
        self._sheet_uuid = sexp.new_uuid()

    # ------------------------------------------------------------------ #
    # Symbol block lookup / caching
    # ------------------------------------------------------------------ #

    def _get_block(self, lib_id: str) -> str:
        if lib_id in self._used_symbol_blocks:
            return self._used_symbol_blocks[lib_id]
        lib_name, symbol_name = lib_id.split(":", 1)
        if lib_name == "gridnet_parts":
            block = sexp.find_symbol_block(self.project_lib_text, symbol_name)
        else:
            text = load_lib_text(lib_name)
            block = sexp.find_symbol_block(text, symbol_name)
            m = re.search(r'\(extends "([^"]+)"\)', block)
            if m:
                # Some KiCad library symbols inherit graphics/pins from a
                # base symbol (e.g. AMS1117-3.3 extends AP1117-15). Flatten
                # into a self-contained copy rather than keeping the
                # `extends` reference, which would need renaming in lockstep
                # with the base's own cache key -- fragile once names get
                # requalified below.
                base_name = m.group(1)
                base = sexp.find_symbol_block(text, base_name)
                sub0 = sexp.find_symbol_block(base, f"{base_name}_0_1").replace(
                    f'"{base_name}_0_1"', f'"{symbol_name}_0_1"', 1
                )
                sub1 = sexp.find_symbol_block(base, f"{base_name}_1_1").replace(
                    f'"{base_name}_1_1"', f'"{symbol_name}_1_1"', 1
                )
                no_extends = re.sub(r'\n\s*\(extends "[^"]+"\)\n', "\n", block, count=1).rstrip()
                assert no_extends.endswith(")")
                block = no_extends[:-1] + sub0 + "\n" + sub1 + "\n\t)\n"
        # A schematic's lib_symbols cache keys each *top-level* entry by the
        # full "LibName:SymbolName" (confirmed against a real KiCad-generated
        # .kicad_sch) -- not the bare symbol name used inside an actual
        # .kicad_sym library file. Without this, the instance's lib_id can't
        # resolve to its cached graphics: properties still render (they live
        # on the instance itself) but the body/pins silently don't. The
        # nested sub-unit names (_0_1 / _1_1) stay BARE, unprefixed -- only
        # the top-level name gets qualified (also confirmed against the real
        # file; qualifying the sub-units too breaks parsing outright).
        block = block.replace(f'(symbol "{symbol_name}"', f'(symbol "{lib_id}"', 1)
        self._used_symbol_blocks[lib_id] = block
        return block

    # ------------------------------------------------------------------ #
    # Placement
    # ------------------------------------------------------------------ #

    def place(
        self,
        lib_id: str,
        ref_prefix: str,
        value: str,
        footprint_override: Optional[str] = None,
        extra_props: Optional[Dict[str, str]] = None,
        ref: Optional[str] = None,
    ) -> "Component":
        # Reference designators are passed in explicitly by the caller, NOT
        # derived from call order. They used to be auto-numbered here, which
        # made every refdes depend on where in build_schematic.py a part was
        # placed -- so inserting a part mid-file silently renumbered every
        # later part of the same prefix, and build_pcb.py's PLACEMENT, keyed
        # by refdes, moved unrelated components to each other's positions
        # without any error (see README.md, "Reference-designator drift").
        if ref is None:
            raise ValueError(f"place({lib_id!r}) needs an explicit ref= (e.g. ref='{ref_prefix}1')")
        if not ref.startswith(ref_prefix):
            raise ValueError(f"ref {ref!r} does not start with its prefix {ref_prefix!r}")
        if ref in self.parts:
            raise ValueError(f"duplicate reference designator {ref!r}")
        self.parts[ref] = self._new(lib_id, ref, value, footprint_override, extra_props or {})
        return self.parts[ref]

    def _new(self, lib_id, ref, value, footprint_override, extra_props) -> "Component":
        block = self._get_block(lib_id)
        comp = Component(lib_id, ref, value, pinmap.pin_positions(block), footprint_override, extra_props)
        self.components.append(comp)
        return comp

    # ------------------------------------------------------------------ #
    # What is connected to what (build_schematic.py)
    # ------------------------------------------------------------------ #

    def net(self, comp: "Component", pin: str, name: str) -> None:
        """This pin is on this net. Where the line runs is layout.py's business."""
        assert pin in comp._pins, f"{comp.ref} has no pin {pin}"
        key = (comp.ref, pin)
        assert self.intent.get(key, name) == name, f"{key}: {self.intent.get(key)} and {name}"
        self.intent[key] = name

    # The same; says that it is a supply or ground pin of the part.
    power_pin = net

    def no_connect(self, comp: "Component", pin: str) -> None:
        """Explicitly mark a pin as intentionally unconnected so ERC's
        `pin_not_connected` check doesn't flag it."""
        self.unused.add((comp.ref, pin))

    def pwr_flag(self, name: str) -> None:
        """A net that is driven, though ERC cannot see it: from outside, or
        through a passive part. layout.py has to draw a PWR_FLAG on it."""
        self.flagged.add(name)

    # ------------------------------------------------------------------ #
    # Drawing (layout.py). All coordinates are whole steps of 1.27mm.
    # ------------------------------------------------------------------ #

    def origin(self, x: int, y: int) -> None:
        self._origin = (x, y)

    def at(self, ref: str, x: int, y: int, rot: int = 0, mirror: bool = False, text: str = "") -> None:
        """Put a part. text: "r" for the texts on the right of an upright part,
        "t" for one line above a lying one ("T": higher), or "dx,dy" for the first line."""
        comp = self.parts[ref]
        assert comp.x is None, f"{ref} is drawn twice"
        comp.x, comp.y, comp.rot, comp.mirror = x + self._origin[0], y + self._origin[1], rot, mirror
        comp.text = text or ("t" if comp.lies() else "r")

    def _point(self, p) -> Tuple[int, int]:
        if isinstance(p, str):
            return self._pin(p)
        return (p[0] + self._origin[0], p[1] + self._origin[1])

    def wire(self, *points) -> None:
        """A line through points: (x, y) or "R1.2"."""
        # Resolved in finish(), when all parts have their place.
        o = self._origin
        self._lines.append([p if isinstance(p, str) else (p[0] + o[0], p[1] + o[1]) for p in points])

    def _pin(self, name: str) -> Tuple[int, int]:
        ref, pin = name.split(".")
        return self.parts[ref].pin_pos(pin)

    def name(self, net: str, x: int, y: int, up: bool = False, left: bool = False) -> None:
        """A net's name, on a wire. Equal names are connected."""
        self.labels.append((self._point((x, y)), net, up, left))

    def power(self, symbol: str, *where) -> None:
        for p in where:
            c = self._virtual("#PWR", symbol)
            c.x, c.y = self._point(p)

    def flag(self, x: int, y: int) -> None:
        c = self._virtual("#FLG", "PWR_FLAG")
        c.x, c.y = self._point((x, y))

    def _virtual(self, prefix: str, symbol: str) -> "Component":
        self._virtual_counts[prefix] = self._virtual_counts.get(prefix, 0) + 1
        return self._new(f"power:{symbol}", f"{prefix}{self._virtual_counts[prefix]}", symbol, None, {})

    def frame(self, x: int, y: int, w: int, h: int, title: str) -> None:
        self.origin(x, y)
        self.graphics.append(("box", x, y, x + w, y + h))
        self.note(3, 5, title, 3.0)

    def note(self, x: int, y: int, text: str, size: float = 1.5) -> None:
        px, py = self._point((x, y))
        self.graphics.append(("text", px, py, text, size))

    def dashes(self, *points) -> None:
        ps = [self._point(p) for p in points]
        for a, b in zip(ps, ps[1:]):
            self.graphics.append(("dash", *a, *b))

    def finish(self) -> None:
        """Splits wires where others end on them, puts the junctions, and
        refuses a drawing that does not say what build_schematic.py says."""
        missing = [c.ref for c in self.components if c.x is None]
        assert not missing, f"not drawn: {missing}"
        for points in self._lines:
            ps = [self._pin(p) if isinstance(p, str) else p for p in points]
            for a, b in zip(ps, ps[1:]):
                assert a != b and (a[0] == b[0] or a[1] == b[1]), f"crooked wire or none: {points} {a} {b}"
                self.wires.append((a, b))
        pins: Dict[Tuple[int, int], List[Tuple[str, str]]] = {}
        for c in self.components:
            if not c.ref.startswith("#"):
                for n in c._pins:
                    pins.setdefault(c.pin_pos(n), []).append((c.ref, n))
        ends = {e for w in self.wires for e in w} | set(pins) | {l[0] for l in self.labels}
        ends |= {(c.x, c.y) for c in self.components if c.ref.startswith("#")}
        pieces = set()
        for a, b in self.wires:
            on = sorted(e for e in ends if min(a[0], b[0]) <= e[0] <= max(a[0], b[0])
                        and min(a[1], b[1]) <= e[1] <= max(a[1], b[1]))
            pieces |= {(p, q) for p, q in zip(on, on[1:])}
        self.wires = sorted(pieces)

        root: Dict[Tuple[int, int], Tuple[int, int]] = {}

        def find(p):
            while root.setdefault(p, p) != p:
                p = root[p]
            return p

        meets: Dict[Tuple[int, int], int] = {}
        for a, b in self.wires:
            root[find(a)] = find(b)
            for e in (a, b):
                meets[e] = meets.get(e, 0) + 1
        for p, stack in pins.items():
            meets[p] = meets.get(p, 0) + len({ref for ref, _ in stack})
        self.junctions = sorted(p for p, n in meets.items() if n > 2)

        # A line that ends in the open carries its name at that end.
        ends = {l[0] for l in self.labels} | {(c.x, c.y) for c in self.components if c.ref.startswith("#")}
        loose = {p for p, n in meets.items() if n == 1 and p not in ends}
        for i, (pos, net, up, left) in enumerate(self.labels):
            for end in loose:
                if end[1] == pos[1] and end[0] > pos[0] and find(end) == find(pos):
                    self.labels[i] = (end, net, False, True)

        names: Dict[Tuple[int, int], set] = {}
        flags = set()
        for pos, net, *_ in self.labels:
            assert pos in meets, f"name {net} at {pos} is on nothing"
            names.setdefault(find(pos), set()).add(net)
        for c in self.components:
            if c.ref.startswith("#PWR"):
                names.setdefault(find((c.x, c.y)), set()).add(c.value)
            elif c.ref.startswith("#"):
                flags.add(find((c.x, c.y)))
        wrong = []
        wired = {e for w in self.wires for e in w}
        for p, stack in pins.items():
            for key in stack:
                drawn, meant = names.get(find(p), set()), self.intent.get(key)
                if meant is None:
                    if p in wired or drawn:
                        wrong.append(f"{key} should not be connected")
                elif drawn != {meant}:
                    wrong.append(f"{key} {p}: is on {sorted(drawn) or 'nothing with a name'}, should be on {meant}")
        flagged = {n for f in flags for n in names.get(f, {"?"})}
        if flagged != self.flagged:
            wrong.append(f"flags: {flagged ^ self.flagged}")
        assert not wrong, "the drawing is wrong:\n" + "\n".join(wrong)
        self.no_connects = sorted({self.parts[r].pin_pos(n) for r, n in self.unused})

    # ------------------------------------------------------------------ #
    # Emission
    # ------------------------------------------------------------------ #

    def _emit_lib_symbols(self) -> str:
        # Power symbols need their block fetched too, from power.kicad_sym.
        parts = []
        seen_names = set()
        for lib_id, block in self._used_symbol_blocks.items():
            lib_name, symbol_name = lib_id.split(":", 1)
            if symbol_name in seen_names:
                continue
            seen_names.add(symbol_name)
            parts.append(sexp.indent(block, 2))
        return "\t(lib_symbols\n" + "\n".join(parts) + "\n\t)\n"

    def _default_footprint(self, lib_id: str) -> str:
        """The symbol definition's own Footprint property (e.g. baked into
        a real KiCad library part, or into one of our custom symbols via
        make_symbol.py) -- used as a fallback so that NOT overriding the
        footprint doesn't silently blank it out on the schematic instance."""
        block = self._used_symbol_blocks.get(lib_id, "")
        m = re.search(r'\(property "Footprint" "([^"]*)"', block)
        return m.group(1) if m else ""

    def _texts(self, comp: "Component") -> List[Tuple[float, float, str]]:
        """Where the designator and the value stand: x, y, justify."""
        x, y = comp.x, comp.y
        if comp.ref.startswith("#"):
            return [(x, y, ""), (x, y + (4 if comp.value == "GND" else -4), "")]
        if comp.text == "r":
            return [(x + 2, y - 1, "left"), (x + 2, y + 1, "left")]
        if comp.text in ("t", "T"):
            y -= 2 if comp.text == "T" else 0
            n = len(comp.ref) + len(comp.value) + 1.5
            return [(x - n * 0.45, y - 2, "left"), (x - n * 0.45 + (len(comp.ref) + 1.5) * 0.9, y - 2, "left")]
        dx, dy = (float(v) for v in comp.text.split(","))
        return [(x + dx, y + dy, "left"), (x + dx, y + dy + 2, "left")]

    def _emit_component(self, comp: "Component") -> str:
        fp = comp.footprint_override or self._default_footprint(comp.lib_id)
        virtual = comp.ref.startswith("#")
        # KiCad turns the texts with the part, so they are turned back here.
        angle = 90 if comp.rot in (90, 270) else 0
        swap = (comp.rot in (90, 180)) != comp.mirror
        texts = []
        for (key, value), (tx, ty, just) in zip((("Reference", comp.ref), ("Value", comp.value)), self._texts(comp)):
            hide = " (hide yes)" if virtual and (key == "Reference" or comp.ref.startswith("#FLG")) else ""
            if swap and just:
                just = {"left": "right", "right": "left"}[just]
            j = f" (justify {just})" if just else ""
            texts.append(
                f'\t\t(property "{key}" "{value}"\n\t\t\t(at {tx * U:.2f} {ty * U:.2f} {angle})\n'
                f"\t\t\t(effects (font (size 1.27 1.27)){j}{hide})\n\t\t)\n"
            )
        for key, value in {"Footprint": fp, **comp.extra_props}.items():
            texts.append(
                f'\t\t(property "{key}" "{value}"\n\t\t\t(at {comp.x * U:.2f} {comp.y * U:.2f} 0)\n'
                f"\t\t\t(effects (font (size 1.27 1.27)) (hide yes))\n\t\t)\n"
            )
        # Every symbol instance needs an `instances` block tying its
        # reference designator to this project/sheet -- without it the
        # body/pins silently fail to render (found by comparing against a
        # real KiCad-generated .kicad_sch). Per-pin uuid overrides are NOT
        # needed for ordinary parts -- adding them crashed kicad-cli outright.
        return (
            f'\t(symbol\n'
            f'\t\t(lib_id "{comp.lib_id}")\n'
            f'\t\t(at {comp.x * U:.2f} {comp.y * U:.2f} {comp.rot})\n'
            + ("\t\t(mirror y)\n" if comp.mirror else "") +
            f'\t\t(unit 1)\n'
            f'\t\t(exclude_from_sim no) (in_bom yes) (on_board yes) (dnp no)\n'
            f'\t\t(uuid "{sexp.new_uuid()}")\n'
            f'{"".join(texts)}'
            f'\t\t(instances\n\t\t\t(project "{self.project_name}"\n'
            f'\t\t\t\t(path "/{self._sheet_uuid}"\n\t\t\t\t\t(reference "{comp.ref}")\n\t\t\t\t\t(unit 1)\n'
            f'\t\t\t\t)\n\t\t\t)\n\t\t)\n'
            f'\t)\n'
        )

    def _emit_wire(self, a: Tuple[int, int], b: Tuple[int, int]) -> str:
        return (
            f"\t(wire\n\t\t(pts (xy {a[0] * U:.2f} {a[1] * U:.2f}) (xy {b[0] * U:.2f} {b[1] * U:.2f}))\n"
            f'\t\t(stroke (width 0) (type default))\n\t\t(uuid "{sexp.new_uuid()}")\n\t)\n'
        )

    def _emit_label(self, pos: Tuple[int, int], text: str, up: bool, left: bool) -> str:
        angle = 90 if up else 180 if left else 0
        return (
            f'\t(label "{text}"\n\t\t(at {pos[0] * U:.2f} {pos[1] * U:.2f} {angle})\n'
            f'\t\t(effects (font (size 1.27 1.27)) (justify {"right" if left else "left"} bottom))\n'
            f'\t\t(uuid "{sexp.new_uuid()}")\n\t)\n'
        )

    def _emit_point(self, kind: str, pos: Tuple[int, int]) -> str:
        more = " (diameter 0) (color 0 0 0 0)" if kind == "junction" else ""
        return f'\t({kind}\n\t\t(at {pos[0] * U:.2f} {pos[1] * U:.2f}){more}\n\t\t(uuid "{sexp.new_uuid()}")\n\t)\n'

    def _emit_graphic(self, kind: str, *v) -> str:
        uid = sexp.new_uuid()
        if kind == "text":
            x, y, text, size = v
            text = text.replace('"', '\\"').replace("\n", "\\n")
            bold = " (bold yes)" if size > 2 else ""
            return (
                f'\t(text "{text}"\n\t\t(exclude_from_sim no)\n\t\t(at {x * U:.2f} {y * U:.2f} 0)\n'
                f'\t\t(effects (font (size {size} {size}){bold}) (justify left))\n\t\t(uuid "{uid}")\n\t)\n'
            )
        x1, y1, x2, y2 = (n * U for n in v)
        if kind == "box":
            return (
                f"\t(rectangle\n\t\t(start {x1:.2f} {y1:.2f})\n\t\t(end {x2:.2f} {y2:.2f})\n"
                f'\t\t(stroke (width 0.2) (type default))\n\t\t(fill (type none))\n\t\t(uuid {uid})\n\t)\n'
            )
        return (
            f"\t(polyline\n\t\t(pts (xy {x1:.2f} {y1:.2f}) (xy {x2:.2f} {y2:.2f}))\n"
            f'\t\t(stroke (width 0.5) (type dash) (color 200 0 0 1))\n\t\t(uuid "{uid}")\n\t)\n'
        )

    def render(self) -> str:
        header = (
            "(kicad_sch\n"
            "\t(version 20250114)\n"
            '\t(generator "gridnet_build_schematic")\n'
            '\t(generator_version "9.0")\n'
            f'\t(uuid "{self._sheet_uuid}")\n'
            '\t(paper "A2")\n'
            f'\t(title_block\n\t\t(title "{self.title}")\n\t\t(rev "{self.rev}")\n\t\t(company "GRIDNET")\n\t)\n'
        )
        body = [self._emit_graphic(*g) for g in self.graphics]
        body += [self._emit_component(c) for c in self.components]
        body += [self._emit_wire(*w) for w in self.wires]
        body += [self._emit_label(*l) for l in self.labels]
        body += [self._emit_point("junction", p) for p in self.junctions]
        body += [self._emit_point("no_connect", p) for p in self.no_connects]
        footer = (
            '\t(sheet_instances\n\t\t(path "/"\n\t\t\t(page "1")\n\t\t)\n\t)\n'
            "\t(embedded_fonts no)\n"
        )
        return header + self._emit_lib_symbols() + "".join(body) + footer + ")\n"


class Component:
    def __init__(
        self,
        lib_id: str,
        ref: str,
        value: str,
        pins: Dict[str, Tuple[float, float]],
        footprint_override: Optional[str],
        extra_props: Dict[str, str],
    ) -> None:
        self.lib_id = lib_id
        self.ref = ref
        self.value = value
        self.x: Optional[int] = None  # in steps of 1.27mm, when it is drawn
        self.y: Optional[int] = None
        self.rot = 0
        self.mirror = False
        self.text = ""
        self._pins = pins
        self.footprint_override = footprint_override
        self.extra_props = extra_props

    def _turned(self, number: str) -> Tuple[int, int]:
        """A pin's place around the part's middle on the sheet, y downwards."""
        lx, ly = (round(v / U) for v in self._pins[number])
        x, y = {0: (lx, ly), 90: (-ly, lx), 180: (-lx, -ly), 270: (ly, -lx)}[self.rot]
        return (-x if self.mirror else x, -y)

    def pin_pos(self, number: str) -> Tuple[int, int]:
        assert self.x is not None, f"{self.ref} is not drawn yet"
        dx, dy = self._turned(number)
        return (self.x + dx, self.y + dy)

    def lies(self) -> bool:
        return len(self._pins) == 2 and self._turned("1")[1] == 0
