"""What this board shares with the Main Board's generator."""

import importlib.util
import sys
from pathlib import Path

MAIN = Path(__file__).resolve().parents[2] / "main-board/kicad_gen"
sys.path.append(str(MAIN))


def main_board_pcb():
    """The Main Board's build_pcb.py, for its functions"""
    spec = importlib.util.spec_from_file_location("main_board_pcb", MAIN / "build_pcb.py")
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module
