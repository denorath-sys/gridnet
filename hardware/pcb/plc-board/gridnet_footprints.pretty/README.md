Project-local footprint library for the PLC/Power Board — same purpose as
the Main Board's `gridnet_footprints.pretty/`: parts not in KiCad's
bundled libraries.

`ESP32-C3-MINI-1.kicad_mod`
---------------------------

Vendored unmodified from Espressif's official KiCad library:
https://github.com/espressif/kicad-libraries, `footprints/Espressif.pretty/ESP32-C3-MINI-1.kicad_mod`,
commit current as of 2026-07-26.

License: [CC-BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/legalcode),
same terms as the Main Board's vendored MINI-1U footprint (see that
directory's README.md) and as every part `build_library.py` copies out of
KiCad's own bundled libraries.

Verified before use: 53 distinct pad numbers (identical layout to the
Main Board's MINI-1U footprint, including the pin-49 3x3 thermal-pad
array), matching Table 3-1 of the ESP32-C3-MINI-1/1U datasheet. This
plain (non-U) variant has an on-module PCB antenna; the -1U has an
on-module W.FL/MHF III jack instead. Neither has an RF pad -- the pad
count and layout are the same for both.

`L_CommonMode_TDK_B82731M.kicad_mod`
-----------------------------------

Drawn here, from the dimensions in [TDK's data sheet](https://www.tdk-electronics.tdk.com/inf/30/db/ind_2008/b82731m_h.pdf): body at most 21 x 15 mm and 20.5 mm high, pins 0.6 mm square,
12.5 mm apart across the windings and 10 mm along them, holes 1.1 mm. Windings 1-4 and 2-3. **Lay a real part on a paper print
at 1:1 before ordering.**

`RV_Littelfuse_TMOV20RP275E.kicad_mod`
--------------------------------------

Drawn here, from the dimensions in Littelfuse's data sheet of 2017-09-14: body at most 23.0 x 9.5 mm, leads
6.5 to 8.5 mm apart along the body and 2.0 to 4.5 mm across it, at most 0.86 mm thick. Pads at the middle of
both ranges, holes 1.2 mm. **Lay a real part on a paper print at 1:1 before ordering.**
