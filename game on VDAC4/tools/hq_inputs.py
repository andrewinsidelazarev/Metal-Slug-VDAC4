"""Content identities for reusable offline assets, including the reference code."""
import hashlib
from prepare_roms import ROOT


def digest(paths):
    result=hashlib.sha256()
    for path in paths:
        result.update(path.name.encode());result.update(b'\0');result.update(path.read_bytes())
    return result.hexdigest()


def anchor_inputs():
    return digest([ROOT/'build/rom_manifest.json',ROOT/'host/hq_catalog.cpp',
                   ROOT/'third_party/metalslug/tests/play_long.txt'])


def cell_inputs():
    return digest([ROOT/'build/rom_manifest.json',ROOT/'tools/build_hq_cells.py',ROOT/'tools/hq_scaler.py',
                   ROOT/'tools/hq_inputs.py',ROOT/'build/hq-catalog/sprites.anchors',ROOT/'build/hq-catalog/fonts.anchors',
                   ROOT.parent/'R-Type VDAC2/Source/Tools/m72_ft812_compositor.py'])
