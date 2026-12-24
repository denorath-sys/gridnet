#!/usr/bin/env python3
"""Make the files a board house wants, and check the parts list against the board.

    python3 production.py [board ...]        # default: all three

Needs KiCad 9's python and kicad-cli. For each board it
  * stops unless DRC finds nothing at all: no violation, no open connection;
  * stops unless every part on the board stands in parts.csv once, with the
    board's value, and parts.csv has nothing that is not on the board;
  * writes production/<board>-gerbers.zip, -bom.csv and -positions.csv, the
    latter two with the column names JLCPCB reads.

The zip has fixed dates inside, so an unchanged board gives an unchanged file.
"""
import csv
import json
import pathlib
import re
import subprocess
import sys
import tempfile
import zipfile

import pcbnew

HERE = pathlib.Path(__file__).resolve().parent
OUT = HERE / "production"
BOARDS = ("plc-board", "main-board", "keyboard-board")


def refs(text):
    for word in text.split():
        span = re.fullmatch(r"([A-Z]+)(\d+)-\1(\d+)", word)
        if span:
            yield from (f"{span[1]}{n}" for n in range(int(span[2]), int(span[3]) + 1))
        else:
            yield word


def natural(ref):
    return re.sub(r"\d+", "", ref), int(re.sub(r"\D", "", ref) or 0)


def cli(*args):
    subprocess.run(["kicad-cli", *map(str, args)], check=True, stdout=subprocess.DEVNULL)


def check_parts(name, board):
    on_board = {fp.GetReference(): fp.GetValue() for fp in board.GetFootprints()
                if not fp.GetAttributes() & pcbnew.FP_BOARD_ONLY}
    listed, faults = {}, []
    with open(HERE / name / "parts.csv", newline="", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            if None in row or None in row.values():
                faults.append(f"wrong number of columns: {row['Refs']}")
                continue
            for ref in refs(row["Refs"]):
                if ref in listed:
                    faults.append(f"{ref} is listed twice")
                if ref not in on_board:
                    faults.append(f"{ref} is not on the board")
                elif row["Value"] not in ("*", on_board[ref]):
                    faults.append(f"{ref} is {row['Value']!r} in the list and {on_board[ref]!r} on the board")
                listed[ref] = row
    faults += [f"{ref} is not in the list" for ref in sorted(on_board.keys() - listed.keys(), key=natural)]
    if faults:
        sys.exit(f"{name}/parts.csv:\n  " + "\n  ".join(faults))
    return listed


def make(name):
    pcb = HERE / name / f"{name}.kicad_pcb"
    board = pcbnew.LoadBoard(str(pcb))
    listed = check_parts(name, board)

    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        cli("pcb", "drc", pcb, "--severity-all", "--format", "json", "-o", tmp / "drc.json")
        report = json.loads((tmp / "drc.json").read_text())
        if report["violations"] or report["unconnected_items"]:
            sys.exit(f"{name}: DRC finds {len(report['violations'])} violations and "
                     f"{len(report['unconnected_items'])} open connections")

        inner = [f"In{i}.Cu" for i in range(1, board.GetCopperLayerCount() - 1)]
        layers = ["F.Cu", *inner, "B.Cu", "F.Paste", "B.Paste", "F.Silkscreen", "B.Silkscreen",
                  "F.Mask", "B.Mask", "Edge.Cuts"]
        files = tmp / "files"
        files.mkdir()
        cli("pcb", "export", "gerbers", pcb, "-l", ",".join(layers), "--no-protel-ext", "-o", f"{files}/")
        cli("pcb", "export", "drill", pcb, "--excellon-separate-th", "-o", f"{files}/")
        cli("pcb", "export", "pos", pcb, "--format", "csv", "--units", "mm", "-o", tmp / "pos.csv")

        OUT.mkdir(exist_ok=True)
        with zipfile.ZipFile(OUT / f"{name}-gerbers.zip", "w", zipfile.ZIP_DEFLATED) as z:
            for path in sorted(files.iterdir()):
                text = re.sub(r"(?m)^(%TF\.CreationDate|; #@! TF\.CreationDate|G04 Created by|; DRILL file).*\n",
                              "", path.read_text(encoding="utf-8"))
                z.writestr(zipfile.ZipInfo(path.name, (2026, 1, 1, 0, 0, 0)), text, zipfile.ZIP_DEFLATED)

        with open(tmp / "pos.csv", newline="", encoding="utf-8") as f, \
             open(OUT / f"{name}-positions.csv", "w", newline="", encoding="utf-8") as g:
            out = csv.writer(g, lineterminator="\n")
            out.writerow(["Designator", "Mid X", "Mid Y", "Layer", "Rotation"])
            for row in sorted(csv.DictReader(f), key=lambda r: natural(r["Ref"])):
                out.writerow([row["Ref"], row["PosX"], row["PosY"], row["Side"], row["Rot"]])

    footprint = {fp.GetReference(): str(fp.GetFPID().GetLibItemName()) for fp in board.GetFootprints()}
    lines = {}
    for ref, row in listed.items():
        lines.setdefault((row["Part"], footprint[ref]), []).append(ref)
    with open(OUT / f"{name}-bom.csv", "w", newline="", encoding="utf-8") as g:
        out = csv.writer(g, lineterminator="\n")
        out.writerow(["Comment", "Designator", "Footprint", "LCSC Part #", "Quantity", "Buy at", "Note"])
        for (part, fp), group in sorted(lines.items(), key=lambda kv: natural(min(kv[1], key=natural))):
            row = listed[group[0]]
            out.writerow([part, ",".join(sorted(group, key=natural)), fp, row["LCSC"], len(group),
                          row["Buy at"], row["Note"]])
    print(f"{name}: {len(listed)} parts, {len(lines)} lines, "
          f"{sum(1 for g in lines.values() if not listed[g[0]]['LCSC'])} without an LCSC number")


for board_name in sys.argv[1:] or BOARDS:
    make(board_name)
