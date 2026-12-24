# Production files

**Do not order from these yet.** The boards have only been checked by programs. Somebody who designs electronics has to
look at them first, above all at the mains side of `plc-board`: [`docs/bring-up.md`](../../../docs/bring-up.md) says at
what, and which parts are hard to get.

For each board: `…-gerbers.zip` (copper, masks, printing, holes), `…-bom.csv` (parts) and `…-positions.csv` (where they
go). `plc-board` has four layers, the others two.

They are made from the KiCad files by [`production.py`](../production.py), which refuses if KiCad's checks find anything or
if a `parts.csv` does not match its board. Do not edit them here.
