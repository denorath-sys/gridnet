#!/usr/bin/env python3
"""The Terminal's case: a floor and a hood, each in two pieces, and a button.

    pip install cadquery trimesh manifold3d
    python3 build_case.py          # checks, then writes the .step and .stl files

Positions come from the two boards' .kicad_pcb files, so the case follows the boards. If one
of the checks fails, nothing is written.

Coordinates in millimetres: X to the right, 0 at the keyboard board's left edge; Y away from
the user, 0 at its front edge; Z up, 0 on the inside of the floor. Two more frames:
  keyboard   x and y as on the board, h above its lower face. It is tilted by TILT.
  display    X as above, u up along the 45 degree face, v inwards from its outside.
"""
import math
import pathlib
import re
import sys

import cadquery as cq
import trimesh

HERE = pathlib.Path(__file__).resolve().parent
PCB = HERE / "../../pcb"

WALL, FLOOR, GAP, FIT = 3.0, 3.0, 1.0, 0.3
BOARD_T = 1.6

# Keyboard
KW, KH, TILT = 292.0, 85.0, 6.0
KZ = 5.0                    # its lower face above the floor, at the front
DECK = 7.6                  # the hood's outside above the board's lower face

# Main Board
MW, MH, MZ = 100.0, 80.0, 5.0
MY = 90.0                   # its front edge

# The outside, seen from the side
FACE_Y, FACE_L = 90.0, 86.0             # where the display's face begins, and its length
X0, X1 = -GAP, KW + GAP                 # the cavity
Y0, Y1 = -GAP, MY + MH + GAP
UPRIGHT = 28.0                          # the back is upright up to here

# Display: ER-TFT050-6-6428, data sheet page 7. The picture's distance from the top is measured in the drawing.
DW, DH = 132.7, 75.8
DX = 108.0 - 12.31 - 54.0               # the picture's middle is the middle of the letters
DU = 7.5                                # high enough for the coin cell and the battery below it
PIC = (12.31, DH - 3.4 - 64.8, 12.31 + 108.0, DH - 3.4)
D_HOLES = [(x, y) for x in (2.6, DW - 2.6) for y in (2.6, DH - 2.6)]
GLASS = 4.45                            # its board stands this far behind the front of its glass, +-0.3
D_POST = 4.8

# Speaker: Same Sky CLS0281MAE-L152. Two ears with holes; the cone comes 1 mm out of the front.
SPK_X, SPK_U, SPK_D, SPK_T = 238.0, 52.0, 28.2, 5.5
SPK_EARS, SPK_SEAT = 32.0, 2.8          # distance of the holes; the front stands this far behind the wall
EAR_V, EAR_T = 0.9, 1.6                 # the ears lie this far behind the front (measured in the drawing)
SMA_X, SMA_Z = 82.0, 17.0

SEAM_FLOOR, SEAM_HOOD = 109.0, 190.0    # not at the same place: each piece ties the two others together
JOINT_FLOOR = (100.0, 122.0, 160.0)     # Y of the screws, at Z = 8

# Screws through the hood's walls into blocks on the floor
SIDE_Z = 0.6
FRONT = (24.0, 56.0, 125.0, 160.0, 196.0, 271.0)
BACK = (20.0, 75.0, 113.0, 215.0, 280.0)
SIDES = (55.0, 128.0)

SUPPORTS = [(36, 34), (90, 51), (144, 34), (198, 51), (238, 17), (256, 51), (274, 34), (274, 68), (290.6, 17), (290.6, 51)]
# Battery: Adafruit 353 (PKCELL ICR18650 6600 mAh), three cells with their protection circuit in one pack
BATT = (121.0, 110.5, 191.0, 167.0, 18.8)    # x0, y0, x1, y1, height: 69 x 55.5 x 18.3 and some room
BATT_CABLE = 100.0                      # data sheet, page 7; it leaves in the middle of the left end

# Heights above the Main Board; everything else counts as 2.8.
HEIGHT = {"J2": 15.0, "J3": 11.0, "J4": 8.7, "J6": 9.5, "J12": 20.0, "SW1": 7.1, "SW2": 5.0, "L1": 3.2,
          "Y1": 4.5, "U9": 5.0, "J1": 3.4, "J9": 2.8, "J10": 2.8, "J11": 2.8}
HOUSING = 14.0                          # length of the usual sockets for 2.54 mm pins


# ---------------------------------------------------------------- the boards

def board(name):
    """ref -> (x, y), box of the part's body, [(x, y) of its holes with their diameter], at the back?"""
    text = (PCB / name / f"{name}.kicad_pcb").read_text()
    out = {}
    for block in re.split(r"\n\t(?=\(footprint )", text)[1:]:
        block = block.split("\n\t)")[0]
        ref = re.search(r'\(property "Reference" "([^"]+)"', block)[1]
        x, y, a = re.search(r"\n\t\t\(at ([-\d.]+) ([-\d.]+)(?: ([-\d.]+))?\)", block).groups()
        x, y, a = float(x), float(y), math.radians(float(a or 0))

        def turn(px, py):
            return x + px * math.cos(a) + py * math.sin(a), y - px * math.sin(a) + py * math.cos(a)

        pts = []
        for kind, body in re.findall(r"\n\t\t\(fp_(line|rect|arc|circle|poly)(.*?)\n\t\t\)", block, re.S):
            if not re.search(r'\(layer "[FB]\.Fab"\)', body):
                continue
            p = [tuple(map(float, q)) for q in re.findall(r"\((?:start|mid|end|center|xy) ([-\d.]+) ([-\d.]+)\)", body)]
            if kind == "circle":
                r = math.dist(*p)
                p = [(p[0][0] + r * i, p[0][1] + r * j) for i in (-1, 1) for j in (-1, 1)]
            if kind == "rect":
                p = [(i[0], j[1]) for i in p for j in p]
            pts += [turn(*q) for q in p]
        holes = []
        for pad in re.findall(r"\n\t\t\(pad (.*?)\n\t\t\)", block, re.S):
            drill = re.search(r"\(drill (?:oval )?([\d.]+)", pad)
            if drill:
                q = re.search(r"\(at ([-\d.]+) ([-\d.]+)", pad)
                holes.append((*turn(float(q[1]), float(q[2])), float(drill[1])))
        if pts:
            bx = (min(p[0] for p in pts), min(p[1] for p in pts), max(p[0] for p in pts), max(p[1] for p in pts))
        else:
            bx = (x, y, x, y)
        out[ref] = ((x, y), bx, holes, '(layer "B.Cu")' in block.split("(property")[0])
    return out


MAIN, KEYS = board("main-board"), board("keyboard-board")


# ---------------------------------------------------------------- shapes

def box(x0, y0, z0, x1, y1, z1):
    return cq.Workplane("XY").box(x1 - x0, y1 - y0, z1 - z0, centered=False).translate((x0, y0, z0))


def cyl(x, y, z0, z1, d):
    return cq.Workplane("XY").circle(d / 2).extrude(z1 - z0).translate((x, y, z0))


def along_x(x0, x1, y, z, d):
    return cq.Workplane("YZ").circle(d / 2).extrude(x1 - x0).translate((x0, y, z))


def along_y(y0, y1, x, z, d):
    return cq.Workplane("XZ").circle(d / 2).extrude(-(y1 - y0)).translate((x, y0, z))


def keyboard(s):
    """From the keyboard's frame, with y turned round (0 to -85), into the case."""
    return s.translate((0, KH, 0)).rotate((0, 0, 0), (1, 0, 0), TILT).translate((0, 0, KZ))


def kbox(x0, y0, h0, x1, y1, h1):
    return keyboard(box(x0, -y1, h0, x1, -y0, h1))


def deck(d):
    """The point of the hood's outside that is d behind the keyboard's front edge."""
    t = math.radians(TILT)
    return d * math.cos(t) - DECK * math.sin(t), KZ + d * math.sin(t) + DECK * math.cos(t)


def deck_at(y):
    t = math.radians(TILT)
    return deck((y + DECK * math.sin(t)) / math.cos(t))[1]


FACE_Z = deck_at(FACE_Y)
R = math.sqrt(0.5)


def face(s):
    """From the display's frame (x, y = u, z = -v) into the case."""
    return s.rotate((0, 0, 0), (1, 0, 0), 45).translate((0, FACE_Y, FACE_Z))


def fbox(x0, u0, v0, x1, u1, v1):
    return face(box(x0, u0, -v1, x1, u1, -v0))


def main_board(x, y):
    return x, MY + MH - y


def mbox(x0, y0, z0, x1, y1, z1):
    return box(x0, MY + MH - y1, MZ + z0, x1, MY + MH - y0, MZ + z1)


TOP_Y, TOP_Z = FACE_Y + FACE_L * R, FACE_Z + FACE_L * R
SIDE = [(Y0 - WALL, -FLOOR), (Y0 - WALL, deck_at(Y0 - WALL) - 1.5), (Y0 - WALL + 1.5, deck_at(Y0 - WALL + 1.5)),
        (FACE_Y, FACE_Z), (TOP_Y, TOP_Z), (TOP_Y + 8, TOP_Z), (Y1 + WALL, UPRIGHT), (Y1 + WALL, -FLOOR)]


def side(x0, x1, inwards=0.0):
    w = cq.Workplane("YZ").polyline(SIDE).close()
    if inwards:
        w = w.offset2D(-inwards, "intersection")
    return w.extrude(x1 - x0).translate((x0, 0, 0))


def cavity():
    return side(X0, X1, WALL).union(box(X0, Y0, -FLOOR - 1, X1, Y1, 1))


def words(text, size, deep=0.6):
    return cq.Workplane("XY").text(text, size, 2 * deep, font="DejaVu Sans", kind="bold").translate((0, 0, -deep))


# ---------------------------------------------------------------- floor

def floor():
    s = box(X0 + FIT, Y0 + FIT, -FLOOR, X1 - FIT, Y1 - FIT, 0)
    for x in FRONT:
        s = s.union(box(x - 3.5, Y0 + FIT, -1, x + 3.5, Y0 + 11, 2.4))
    for x in BACK:
        s = s.union(box(x - 4, Y1 - 11, -1, x + 4, Y1 - FIT, 4.2))
    for y in SIDES:
        s = s.union(box(X0 + FIT, y - 4, -1, X0 + 11, y + 4, 4.2)).union(box(X1 - 11, y - 4, -1, X1 - FIT, y + 4, 4.2))
    # Keyboard: posts with screws, and rests under the right block and the middle of the letters
    under = box(X0, Y0, -1, X1, Y1, 100)
    for ref, (at, *_ ) in KEYS.items():
        if ref[0] == "H":
            s = s.union(keyboard(cyl(at[0], -at[1], -25, 0, 6)).intersect(under))
    for x, y in SUPPORTS:
        s = s.union(keyboard(cyl(x, -y, -25, 0, 4 if x < 290 else 2.6)).intersect(under))
    # Main Board
    for ref in ("H1", "H2", "H3", "H4"):
        x, y = main_board(*MAIN[ref][0])
        s = s.union(cyl(x, y, -1, MZ, 7)).cut(cyl(x, y, -2, MZ + 1, 2.5))
    # The two halves of the floor are screwed together through this rib
    rib = box(SEAM_FLOOR - 4, MY + 4, -1, SEAM_FLOOR + 9, Y1 - 4, 14)
    s = s.union(rib)
    for y in JOINT_FLOOR:
        s = s.cut(along_x(SEAM_FLOOR - 5, SEAM_FLOOR, y, 8, 3.4)).cut(along_x(SEAM_FLOOR - 0.01, SEAM_FLOOR + 10, y, 8, 2.5))
    # Battery: a frame, and four slots for two cable ties
    x0, y0, x1, y1, _h = BATT
    ring = box(x0 - 3, y0 - 3, -1, x1 + 3, y1 + 3, 9).cut(box(x0 - .5, y0 - .5, -1, x1 + .5, y1 + .5, 10))
    ring = ring.cut(box(x0 + 12, y0 - 4, 0, x1 - 12, y1 + 4, 10).cut(
        box(x0 + 12, y0 - 4, 0, x0 + 24, y1 + 4, 10)).cut(box(x1 - 24, y0 - 4, 0, x1 - 12, y1 + 4, 10)))
    for x in (x0 + 15, x1 - 21):
        ring = ring.cut(box(x, y0 - 4, 1.5, x + 6, y1 + 4, 4))
    y = (y0 + y1) / 2                   # the cable's way out, through frame and rib
    s = s.union(ring).cut(box(SEAM_FLOOR - 5, y - 6, 5, x0 + 1, y + 6, 20))
    # The screws' holes come last, so that nothing fills them
    for ref, (at, *_ ) in KEYS.items():
        if ref[0] == "H":
            s = s.cut(keyboard(cyl(at[0], -at[1], -7, 1, 2.0)))
    for x in FRONT:
        s = s.cut(along_y(Y0 - 1, Y0 + 10, x, SIDE_Z, 2.5))
    for x in BACK:
        s = s.cut(along_y(Y1 - 10, Y1 + 1, x, SIDE_Z, 2.5))
    for y in SIDES:
        s = s.cut(along_x(X0 - 1, X0 + 10, y, SIDE_Z, 2.5)).cut(along_x(X1 - 10, X1 + 1, y, SIDE_Z, 2.5))
    left = box(X0 - 50, Y0 - 50, -50, SEAM_FLOOR, Y1 + 50, 200)
    return s.intersect(left), s.cut(left)


# ---------------------------------------------------------------- hood

def opening(ref):
    """Middle of the opening in the left wall: Y, Z."""
    if ref == "SW1":                    # the button's axis is half way between its two pins, 3.5 above the board
        a, b = [h for h in MAIN["SW1"][2] if h[2] < 1.1]
        return main_board(0, (a[1] + b[1]) / 2)[1], MZ + BOARD_T + 3.5
    y = main_board(*MAIN[ref][0])[1]
    return y, MZ + BOARD_T + {"J1": 1.63, "J5": 1.0, "D1": 0.5, "D2": 0.5}[ref]


HOOD_JOINT = []          # Y, Z of the screws between the hood's halves
for _u in (22.0, 74.0):  # on the face, 7.5 behind its outside
    HOOD_JOINT.append((FACE_Y + (_u + 7.5) * R, FACE_Z + (_u - 7.5) * R))
HOOD_JOINT.append((Y1 + WALL - 11.6, 38.0))


def hood():
    s = side(X0 - WALL, X1 + WALL).cut(cavity())
    # A thicker rim where the halves meet, growing at 45 degrees so that it prints without support
    c, long = SEAM_HOOD, 14.0
    core = side(c - long, c + long, WALL)
    bore = side(c - 4, c + 4, WALL + 9)
    for i in range(18):
        t = 0.5 * i
        for a, b in ((c - 4 - t - 0.5, c - 4 - t), (c + 4 + t, c + 4 + t + 0.5)):
            bore = bore.union(side(a, b, WALL + 9 - t - 0.5 + 1e-3))
    rim = core.cut(bore).cut(side(c - long - 1, c - 13, WALL)).cut(side(c + 13, c + long + 1, WALL))
    rim = rim.intersect(box(0, FACE_Y + 6, 27, X1, Y1, 200))
    s = s.union(rim)
    # Keys
    s = s.cut(kbox(-0.5, 16.6, 2, 216.3, KH + 0.5, 30)).cut(kbox(219.7, -0.5, 2, KW + 0.5, KH + 0.5, 30))
    # Display: window with a bevel, four posts
    x0, u0, x1, u1 = DX + PIC[0] - 1, DU + PIC[1] - 1, DX + PIC[2] + 1, DU + PIC[3] + 1
    s = s.cut(fbox(x0, u0, -1, x1, u1, WALL + 1))
    bevel = cq.Workplane("XY").rect(x1 - x0, u1 - u0).workplane(offset=2.0).rect(x1 - x0 + 4, u1 - u0 + 4).loft()
    s = s.cut(face(bevel.translate(((x0 + x1) / 2, (u0 + u1) / 2, -1.99))))
    for x, u in D_HOLES:
        s = s.union(face(cyl(DX + x, DU + u, -WALL - D_POST, -WALL + 0.5, 5.8)))
    for x, u in D_HOLES:
        s = s.cut(face(cyl(DX + x, DU + u, -WALL - D_POST - 1, -1.4, 2.5)))
    # Speaker
    v = WALL + SPK_SEAT
    s = s.union(face(cyl(SPK_X, SPK_U, -v, -WALL + 0.5, 30).cut(cyl(SPK_X, SPK_U, -v - 1, -WALL, 25.8))))
    for x in (SPK_X - SPK_EARS / 2, SPK_X + SPK_EARS / 2):
        s = s.union(face(cyl(x, SPK_U, -v - EAR_V + 0.1, -WALL + 0.5, 5.8).cut(cyl(SPK_X, SPK_U, -v - 3, -v, SPK_D + 0.6))))
        s = s.cut(face(cyl(x, SPK_U, -v - 3, -1.0, 2.0)))
    for n, r in ((1, 0.0), (6, 4.2), (12, 8.4), (18, 11.6)):
        for i in range(n):
            a = 2 * math.pi * i / n
            s = s.cut(face(cyl(SPK_X + r * math.cos(a), SPK_U + r * math.sin(a), -WALL - 0.01, 1, 2.2)))
    s = s.cut(face(words("GRIDNET", 11).translate((SPK_X, 20, 0))))
    # Left side: button, plug, card, two lights
    a = X0 - WALL - 1
    y, z = opening("SW1")
    s = s.cut(along_x(a, X0 + 1, y, z, 6.0)).cut(along_x(X0 - 1.5, X0 + 1, y, z, 9.0))
    y, z = opening("J1")
    s = s.cut(box(a, y - 6.5, z - 3.9, X0 + 1, y + 6.5, z + 3.9))
    y, z = opening("J5")
    s = s.cut(box(a, y - 9, z - 6.5, X0 + 1, y + 9, z + 6.5))
    for ref in ("D1", "D2"):
        y, z = opening(ref)
        s = s.cut(along_x(a, X0 + 1, y, z, 1.9))
    for text, y in (("ON", opening("SW1")[0]), ("USB", opening("J1")[0]), ("SD", opening("J5")[0])):
        t = words(text, 4.5).rotate((0, 0, 0), (1, 0, 0), 90).rotate((0, 0, 0), (0, 0, 1), -90)
        s = s.cut(t.translate((X0 - WALL, y, 20.5)))
    # Back: antenna
    s = s.cut(along_y(Y1 - 1, Y1 + WALL + 1, SMA_X, SMA_Z, 6.5))
    # Screws
    for x in FRONT:
        s = s.cut(along_y(Y0 - WALL - 1, Y0 + 1, x, SIDE_Z, 3.4)).cut(along_y(Y0 - WALL - 1, Y0 - WALL + 1.2, x, SIDE_Z, 6.4))
    for x in BACK:
        s = s.cut(along_y(Y1 - 1, Y1 + WALL + 1, x, SIDE_Z, 3.4)).cut(along_y(Y1 + WALL - 1.2, Y1 + WALL + 1, x, SIDE_Z, 6.4))
    for y in SIDES:
        s = s.cut(along_x(X0 - WALL - 1, X0 + 1, y, SIDE_Z, 3.4)).cut(along_x(X0 - WALL - 1, X0 - WALL + 1.2, y, SIDE_Z, 6.4))
        s = s.cut(along_x(X1 - 1, X1 + WALL + 1, y, SIDE_Z, 3.4)).cut(along_x(X1 + WALL - 1.2, X1 + WALL + 1, y, SIDE_Z, 6.4))
    for y, z in HOOD_JOINT:             # heads on the left, thread on the right
        s = s.cut(along_x(c - 5, c, y, z, 3.4)).cut(along_x(c - 30, c - 4, y, z, 6.8)).cut(along_x(c - 0.01, c + 9, y, z, 2.5))
    left = box(X0 - 50, Y0 - 50, -50, c, Y1 + 50, 200)
    return s.intersect(left), s.cut(left)


def button():
    y, z = opening("SW1")
    s = along_x(X0 - WALL - 1.2, X0 - 0.5, y, z, 5.5).union(along_x(X0 - 1.4, X0 - 0.4, y, z, 8.4))
    return s


# ---------------------------------------------------------------- what goes in

def contents():
    """Two tables, name -> solid: what is fixed to the floor, and what is fixed to the hood."""
    fixed, on_hood = {}, {}
    keys = kbox(0, 0, 0, KW, KH, BOARD_T)
    for ref, (at, *_ ) in KEYS.items():
        if ref[0] == "H":
            keys = keys.cut(keyboard(cyl(at[0], -at[1], -1, 3, 2.7)))
            fixed["head " + ref] = keyboard(cyl(at[0], -at[1], BOARD_T + 0.01, BOARD_T + 2.4, 5.0))
    fixed["keyboard board"] = keys
    pins, small = None, None
    for ref, (at, bx, holes, back) in KEYS.items():
        if ref.startswith("SW"):
            for x, y, _d in holes:
                p = cyl(x, -y, -3.3, -0.01, 1.6 if _d < 3 else _d)
                pins = p if pins is None else pins.add(p)
        elif back and ref[0] in "CRDU":
            p = box(bx[0] - .5, -bx[3] - .5, -1.8, bx[2] + .5, -bx[1] + .5, -0.01)
            small = p if small is None else small.add(p)
    fixed["keys' pins"] = keyboard(cq.Workplane(obj=cq.Compound.makeCompound(pins.vals())))
    fixed["keyboard's parts"] = keyboard(cq.Workplane(obj=cq.Compound.makeCompound(small.vals())))
    for name, x0, y0, x1 in (("letters", 0.2, 17.2, 215.8), ("right block", 220.2, 0.2, KW - 0.2)):    # caps get narrower towards the top
        fixed[name] = kbox(x0, y0, BOARD_T + 5, x1, KH - 0.2, 8).union(kbox(x0 + 1.5, y0 + 1.5, 8, x1 - 1.5, KH - 1.7, 13))
    for ref in ("J1", "J2"):            # angled pins, their sockets point to the back
        xs = [h[0] for h in KEYS[ref][2]]
        y = KEYS[ref][0][1]
        fixed["keyboard " + ref] = kbox(min(xs) - 1.3, y - 4.04 - HOUSING, -2.8, max(xs) + 1.3, y + 1.3, -0.1)
    xs = [h[0] for h in KEYS["J3"][2]]
    fixed["keyboard J3"] = kbox(min(xs) - 1.3, KEYS["J3"][0][1] - 1.3, -8.7, max(xs) + 1.3, KEYS["J3"][0][1] + 1.3, -0.1)

    pcb, tails = mbox(0, 0, 0, MW, MH, BOARD_T), None
    for ref, (at, bx, holes, _b) in MAIN.items():
        if ref[0] == "H":
            x, y = main_board(*at)
            pcb = pcb.cut(cyl(x, y, 0, 20, 3.2))
            fixed["Main Board's screw " + ref] = cyl(x, y, MZ + BOARD_T + .01, MZ + BOARD_T + 2.5, 6.0)
            continue
        low = BOARD_T + 0.01
        if ref == "J5":                 # the card can be out
            bx = (at[0] - 5.7, bx[1], bx[2], bx[3])
        fixed["Main Board " + ref] = mbox(bx[0], bx[1], low, bx[2], bx[3], BOARD_T + HEIGHT.get(ref, 2.8))
        if ref in ("J9", "J10", "J11"):
            y = at[1] + 4.04
            fixed["socket of " + ref] = mbox(bx[0], y, low, bx[2], y + HOUSING, BOARD_T + 2.8)
        for x, y, _d in holes:
            p = cyl(*main_board(x, y), MZ - 3.3, MZ - 0.01, 1.8)
            tails = p if tails is None else tails.add(p)
    fixed["Main Board"] = pcb
    fixed["Main Board's pins"] = cq.Workplane(obj=cq.Compound.makeCompound(tails.vals()))
    fixed["battery"] = box(*BATT[:2], 0.01, *BATT[2:])

    v = WALL + D_POST
    module = fbox(DX, DU, v + 0.01, DX + DW, DU + DH, v + BOARD_T)
    for x, u in D_HOLES:
        module = module.cut(face(cyl(DX + x, DU + u, -20, 0, 3.2)))
        on_hood[f"display's screw {x:.0f},{u:.0f}"] = face(cyl(DX + x, DU + u, -v - 4.1, -v - BOARD_T - .01, 6.0))
    on_hood["display's board"] = module
    on_hood["display's glass"] = fbox(DX + 5.9, DU - .15, v - GLASS, DX + 5.9 + 120.9, DU + DH, v)
    on_hood["display's back"] = fbox(DX + 6, DU - .15, v + BOARD_T + .01, DX + DW - 6, DU + DH, v - GLASS + 10.8)
    top = DU + DH - 7.21 - 10.16 - 3.08              # pin 1 of JP1
    on_hood["display's plug"] = fbox(DX + DW - 5.1, top - 5.5 * 2.54 - 1.3, v + BOARD_T + .02, DX + DW, top + 1.3, v + BOARD_T + 2.5 + HOUSING + 6)
    v = WALL + SPK_SEAT
    ears = face(cq.Workplane("XY").slot2D(SPK_EARS + 5.6, 5.6).extrude(EAR_T).translate((SPK_X, SPK_U, -v - EAR_V - EAR_T)))
    for n, x in enumerate((SPK_X - SPK_EARS / 2, SPK_X + SPK_EARS / 2)):
        ears = ears.cut(face(cyl(x, SPK_U, -20, 0, 3.0)))
        on_hood[f"speaker's screw {n + 1}"] = face(cyl(x, SPK_U, -v - EAR_V - EAR_T - 2.2, -v - EAR_V - EAR_T - .01, 5.0))
    on_hood["speaker"] = face(cyl(SPK_X, SPK_U, -v - SPK_T, -v - .01, SPK_D)).union(ears)
    on_hood["speaker's cone"] = face(cyl(SPK_X, SPK_U, -v, -v + 1.0, 25.2))
    on_hood["antenna socket"] = along_y(Y1 - 12, Y1 - .01, SMA_X, SMA_Z, 9.3)
    return fixed, on_hood


# ---------------------------------------------------------------- checks

def mesh(shape):
    v, f = shape.val().tessellate(0.05, 0.2)
    m = trimesh.Trimesh([p.toTuple() for p in v], f)
    m.merge_vertices(digits_vertex=4)
    m.update_faces(m.nondegenerate_faces())
    return m


def apart(a, b):
    p, q = a.val().BoundingBox(), b.val().BoundingBox()
    return (p.xmax < q.xmin or q.xmax < p.xmin or p.ymax < q.ymin or q.ymax < p.ymin or p.zmax < q.zmin or q.zmax < p.zmin)


def overlap(a, b):
    if apart(a, b):
        return 0.0
    return sum(s.Volume() for s in a.intersect(b).solids().vals())


def one(s):
    """A single shape, so that bounding boxes cover all of it."""
    v = s.vals()
    return s if len(v) == 1 else cq.Workplane(obj=cq.Compound.makeCompound(v))


PRINT = {"floor-left": None, "floor-right": None, "hood-left": -90, "hood-right": 90, "button": 90}


def as_printed(name, s):
    if PRINT[name]:                     # the hood's halves stand on their end walls, the button on its flange
        s = s.rotate((0, 0, 0), (0, 1, 0), PRINT[name])
    bb = s.val().BoundingBox()
    return s.translate((-bb.xmin, -bb.ymin, -bb.zmin))


def check(parts):
    bad = []

    def need(ok, text):
        print(("ok    " if ok else "WRONG ") + text)
        if not ok:
            bad.append(text)

    for name, s in parts.items():
        need(s.val().isValid() and s.solids().size() == 1, f"{name} is one valid solid")
        need(mesh(s).is_watertight, f"{name} has a closed surface")
        bb = as_printed(name, s).val().BoundingBox()
        a, b = sorted((bb.xlen, bb.ylen))
        need(b <= 220 and a <= 210 and bb.zlen <= 210, f"{name} fits a printer of 220 x 210 x 210: {b:.0f} x {a:.0f} x {bb.zlen:.0f}")
    names = list(parts)
    for i, a in enumerate(names):
        for b in names[i + 1:]:
            need(overlap(parts[a], parts[b]) < 0.01, f"{a} and {b} do not cut into each other")

    need(all(h in MAIN for h in ("H1", "H2", "H3", "H4")), "the Main Board has its four holes")
    fixed, on_hood = contents()
    fixed, on_hood = {k: one(v) for k, v in fixed.items()}, {k: one(v) for k, v in on_hood.items()}
    everything = {**fixed, **on_hood}
    hit = [(n, p) for n, s in everything.items() for p, c in parts.items() if overlap(s, c) > 0.01]
    need(not hit, f"{len(everything)} things inside are clear of the case" + (f": {hit}" if hit else ""))
    # Things on one board are the board's business (KiCad checks them); here it is one group against another.
    def group(n):
        return next((g for g in ("Main Board", "socket of", "key", "letters", "right block", "head", "display", "speaker") if n.startswith(g)), n)
    same = {"socket of": "Main Board", "letters": "key", "right block": "key", "head": "key"}
    clash = []
    items = list(everything.items())
    for i, (a, s) in enumerate(items):
        for b, t in items[i + 1:]:
            ga, gb = (same.get(group(n), group(n)) for n in (a, b))
            if ga != gb and overlap(s, t) > 0.01:
                clash.append((a, b))
    need(not clash, "and clear of each other" + (f": {clash}" if clash else ""))
    lift = []
    hoods = [parts["hood-left"], parts["hood-right"]] + list(on_hood.values())
    for dz in (1.5, 4, 8, 14, 22, 35):
        for h in hoods:
            m = h.translate((0, 0, dz))
            lift += [(dz, n) for n, s in fixed.items() if overlap(m, s) > 0.01]
    need(not lift, "the hood with the display lifts straight off" + (f": {lift[:6]}" if lift else ""))

    # Openings
    left = parts["hood-left"]
    y, z = opening("J1")
    plug = box(X0 - WALL - 20, y - 6.2, z - 3.3, X0 - 0.2, y + 6.2, z + 3.3).union(box(X0 - 1, y - 4.2, z - 1.2, 6, y + 4.2, z + 1.2))
    need(overlap(plug, left) < 0.01, "a USB-C plug of 12.4 x 6.6 goes in")
    mouth = MAIN["J1"][1][0]
    need(0 <= mouth < 0.7, f"the USB-C socket's mouth is at the board's edge ({mouth:.2f})")
    card = MAIN["J5"][0][0] - 5.7
    need(0 <= card < 1.6, f"the card's mouth is at the board's edge ({card:.2f})")
    y, z = opening("J5")
    need(overlap(box(X0 - 20, y - 5.7, z - 5.5, card, y + 5.7, z + 5.5), left) < 0.01, "there is room for two fingertips at the card")
    y, z = opening("SW1")
    tip = MAIN["SW1"][1][0]
    b = parts["button"].val().BoundingBox()
    need(0.1 < tip - b.xmax < 1.0 and tip > X0, f"the button stops {tip - b.xmax:.2f} short of the switch")
    need(b.xmin < X0 - WALL - 0.8, "and stands out of the wall")
    s = parts["button"].translate((0.9, 0, 0))
    need(overlap(s, left) < 0.01, "and moves 0.9 mm")
    need(0.3 <= D_POST - GLASS <= 0.6, f"the display's glass is {D_POST - GLASS:.2f} behind the window, with its tolerance of 0.3")
    pic = fbox(DX + PIC[0], DU + PIC[1], -5, DX + PIC[2], DU + PIC[3], WALL + .1)
    need(overlap(pic, left) < 0.01, "the whole picture can be seen")
    glass = (DX + 5.9, DU - .15, DX + 126.8, DU + DH)
    w = (DX + PIC[0] - 1, DU + PIC[1] - 1, DX + PIC[2] + 1, DU + PIC[3] + 1)
    need(w[0] - glass[0] > 3 and w[1] - glass[1] > 3 and glass[2] - w[2] > 3 and glass[3] - w[3] > 1.5, "and the window's edge covers the glass's edge all round")

    # Screws: 12 mm from under the head. None may reach the cells or come out inside a board.
    x0, y0, x1, y1, h = BATT
    cells = box(x0 - 3, y0 - 3, 0, x1 + 3, y1 + 3, h + 3)
    screws = [along_y(Y0 - WALL + 1.2, Y0 - WALL + 13.2, x, SIDE_Z, 3) for x in FRONT]
    screws += [along_y(Y1 + WALL - 13.2, Y1 + WALL - 1.2, x, SIDE_Z, 3) for x in BACK]
    for y in SIDES:
        screws += [along_x(X0 - WALL + 1.2, X0 - WALL + 13.2, y, SIDE_Z, 3), along_x(X1 + WALL - 13.2, X1 + WALL - 1.2, y, SIDE_Z, 3)]
    screws += [along_x(SEAM_FLOOR - 4, SEAM_FLOOR + 8, y, 8, 3) for y in JOINT_FLOOR]
    screws += [along_x(SEAM_HOOD - 4, SEAM_HOOD + 8, y, z, 3) for y, z in HOOD_JOINT]
    need(all(overlap(s, cells) < 0.01 for s in screws), "no screw comes within 3 mm of the cells")
    need(all(overlap(s, t) < 0.01 for s in screws for t in everything.values()), "no screw touches anything inside")
    whole = {"floor": ("floor-left", "floor-right"), "hood": ("hood-left", "hood-right")}
    solid = {k: [parts[n] for n in v] for k, v in whole.items()}
    bite = min(sum(overlap(s, p) for p in solid["floor"]) for s in screws[:len(FRONT) + len(BACK) + 4])
    need(bite > 14, "each of the hood's screws bites into the floor")
    bite = min(overlap(s, parts["hood-right"]) for s in screws[-len(HOOD_JOINT):])
    need(bite > 10, "and so do those between the hood's halves")
    drivers = [along_x(SEAM_HOOD - 110, SEAM_HOOD - 4, y, z, 6.0) for y, z in HOOD_JOINT]
    need(all(overlap(d, left) < 0.01 for d in drivers), "a screwdriver reaches them, before the display is in")

    # Cables
    x, y = main_board(*MAIN["J2"][0])
    way = math.dist((BATT[0], (BATT[1] + BATT[3]) / 2, 9.0), (x, y, MZ + BOARD_T + HEIGHT["J2"]))
    need(way < BATT_CABLE - 5, f"the battery's cable of {BATT_CABLE:.0f} mm reaches J2, {way:.0f} mm away")

    end = [x for x, _y in SUPPORTS if x > 285]
    need(len(end) >= 2, "the keyboard's free right end lies on rests")
    return bad


def build():
    fl, fr = floor()
    hl, hr = hood()
    return {"floor-left": fl, "floor-right": fr, "hood-left": hl, "hood-right": hr, "button": button()}


def main():
    parts = {k: one(v) for k, v in build().items()}
    bad = check(parts)
    if bad:
        sys.exit(f"{len(bad)} checks failed; nothing written")
    grams = 0
    for name, s in parts.items():
        cq.exporters.export(s, str(HERE / f"terminal-{name}.step"))
        mesh(as_printed(name, s)).export(HERE / f"terminal-{name}.stl")
        g = s.val().Volume() / 1000 * 1.27
        grams += g
        print(f"{name}: {g:.0f} g")
    bb = cq.Compound.makeCompound([s.val() for n, s in parts.items() if n != "button"]).BoundingBox()
    print(f"outside {bb.xlen:.1f} x {bb.ylen:.1f} x {bb.zlen:.1f} mm, {grams:.0f} g of PETG if printed solid")


if __name__ == "__main__":
    main()
