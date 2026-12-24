"""Write ../gridnet_parts.kicad_sym and the footprint of a key."""

import common  # noqa: F401  (the path)
from make_symbol import Pin, build_symbol

L, R = "left", "right"
# Pins from the data sheet V2.8, chapter 3.1, "CH32V203K8T6".
MCU = [("1", "VDD", "pwr", L), ("17", "VDD", "pwr", L), ("5", "VDDA", "pwr", L), ("4", "NRST", "in", L), ("31", "BOOT0/PB8", "bidi", L)]
MCU += [(str(6 + i), f"PA{i}", "bidi", L) for i in range(8)] + [("16", "VSS", "pwr", L), ("32", "VSS", "pwr", L)]
MCU += [("14", "PB0", "bidi", R), ("15", "PB1", "bidi", R)] + [(str(26 + i), f"PB{3 + i}", "bidi", R) for i in range(5)]
MCU += [("18", "PA8", "bidi", R), ("19", "PA9/TX", "bidi", R), ("20", "PA10/RX", "bidi", R), ("23", "PA13/SWDIO", "bidi", R),
        ("24", "PA14/SWCLK", "bidi", R), ("21", "PA11", "bidi", R), ("22", "PA12", "bidi", R), ("25", "PA15", "bidi", R),
        ("2", "PD0/OSC_IN", "bidi", R), ("3", "PD1/OSC_OUT", "bidi", R)]
assert sorted(int(p[0]) for p in MCU) == list(range(1, 33))

with open("../gridnet_parts.kicad_sym", "w", encoding="utf-8") as f:
    f.write('(kicad_symbol_lib\n\t(version 20241209)\n\t(generator "gridnet_build_library")\n\t(generator_version "9.0")\n')
    f.write(build_symbol("CH32V203K8T6", "U", "Package_QFP:LQFP-32_7x7mm_P0.8mm", [Pin(*p) for p in MCU],
                         "WCH RISC-V microcontroller, 64 KB flash, 20 KB RAM, LQFP-32", "https://www.lcsc.com/product-detail/C5372188.html",
                         verified=True))
    f.write(")\n")

# The switch. Pins and posts: as in github.com/kiswitch/kiswitch (SW_Kailh_Choc_V1) and in
# github.com/keebio/Keebio-Parts.pretty (Kailh-PG1350-1u), which agree but for the size of the holes. The larger
# holes were taken for the posts. The second one has the light at (0, -4.8); Kailh's drawing gives its window 5 x 3.15 mm.
HOLES = [("1", 0, 5.9, 2.2, 1.2), ("2", -5, 3.8, 2.2, 1.2), ("", 0, 0, 3.45, 3.45), ("", -5.5, 0, 1.9, 1.9), ("", 5.5, 0, 1.9, 1.9)]


def lines(points, layer, width):
    return "".join(f'\t(fp_line (start {a} {b}) (end {c} {d}) (stroke (width {width}) (type solid)) (layer "{layer}"))\n'
                   for (a, b), (c, d) in zip(points, points[1:] + points[:1]))


def box(x, y):
    return [(-x, -y), (x, -y), (x, y), (-x, y)]


text = '(footprint "SW_Kailh_PG1350_LED"\n\t(version 20241229)\n\t(generator "gridnet_build_library")\n\t(layer "F.Cu")\n'
text += '\t(descr "Kailh PG1350 (Choc V1) key switch, with room for an LED under its window")\n\t(attr through_hole)\n'
for name, value, y, layer in (("Reference", "REF**", 0, "F.SilkS"), ("Value", "SW_Kailh_PG1350_LED", 9.5, "F.Fab")):
    text += f'\t(property "{name}" "{value}" (at 0 {y} 0) (layer "{layer}") (effects (font (size 0.8 0.8) (thickness 0.12))))\n'
text += lines(box(7.5, 7.5), "F.Fab", 0.1) + lines(box(2.5, 1.575), "Dwgs.User", 0.05).replace("-1.575)", "-6.375)").replace(" 1.575)", " -3.225)")
# The body, corners only, so that rows of keys do not print over each other
for sx in (-1, 1):
    for sy in (-1, 1):
        x, y = 7.6 * sx, 7.6 * sy
        text += f'\t(fp_line (start {x - 2 * sx} {y}) (end {x} {y}) (stroke (width 0.12) (type solid)) (layer "F.SilkS"))\n'
        text += f'\t(fp_line (start {x} {y}) (end {x} {y - 2 * sy}) (stroke (width 0.12) (type solid)) (layer "F.SilkS"))\n'
# The LED stands inside the switch, so the courtyard has a notch there.
notch = [(-7.75, -7.75), (-2.4, -7.75), (-2.4, -3.3), (2.4, -3.3), (2.4, -7.75), (7.75, -7.75), (7.75, 7.75), (-7.75, 7.75)]
text += lines(notch, "F.CrtYd", 0.05)
for number, x, y, size, drill in HOLES:
    kind = "thru_hole" if number else "np_thru_hole"
    text += f'\t(pad "{number}" {kind} circle (at {x} {y}) (size {size} {size}) (drill {drill}) (layers "*.Cu" "*.Mask"))\n'
with open("../gridnet_footprints.pretty/SW_Kailh_PG1350_LED.kicad_mod", "w", encoding="utf-8") as f:
    f.write(text + '\t(model "${KIPRJMOD}/gridnet_footprints.pretty/SW_Kailh_PG1350.wrl"\n'
            "\t\t(offset (xyz 0 0 0)) (scale (xyz 1 1 1)) (rotate (xyz 0 0 0)))\n)\n")

# A plain model of the switch for the pictures: housing, stem, pins. Measured from nothing but the outline.
BOXES = [((-7.5, -7.5, 0), (7.5, 7.5, 0.8), (.16, .15, .14)), ((-6.9, -6.9, 0.8), (6.9, 6.9, 5.0), (.13, .12, .11)),
         ((-5.0, -2.3, 5.0), (5.0, 2.3, 6.4), (.45, .20, .08)), ((-1.7, -1.7, -2.2), (1.7, 1.7, 0), (.13, .12, .11)),
         ((-0.4, -6.0, -2.8), (0.4, -5.8, 0), (.8, .7, .4)), ((-5.4, -3.9, -2.8), (-4.6, -3.7, 0), (.8, .7, .4))]
wrl = "#VRML V2.0 utf8\n"
for low, high, colour in BOXES:
    middle = [(a + b) / 2 / 2.54 for a, b in zip(low, high)]
    size = [(b - a) / 2.54 for a, b in zip(low, high)]
    wrl += ("Transform { translation %.4f %.4f %.4f children Shape { appearance Appearance { material Material { diffuseColor %.2f %.2f %.2f "
            "specularColor .1 .1 .1 shininess .3 } } geometry Box { size %.4f %.4f %.4f } } }\n" % (*middle, *colour, *size))
with open("../gridnet_footprints.pretty/SW_Kailh_PG1350.wrl", "w", encoding="utf-8") as f:
    f.write(wrl)
print("wrote the symbol, the footprint and its model")
