#!/usr/bin/env python3
# Construit Engine/assets/fonts/Icons.ttf, les pictogrammes de FluxUI : un sous-ensemble de la police Lucide (licence
# ISC, https://lucide.dev), où l'icône n° i de l'énumération Flux::UI::Icon (Icons.hpp) est le caractère U+E000 + i.
# Font::Load en fait des glyphes MSDF dans l'atlas de la police de l'interface : un seul appel de dessin, nets à
# toutes les tailles.
#
# Pour ajouter une icône : l'ajouter à la fin de l'énumération (les numéros d'avant ne changent pas pour le jeu), puis
# son nom Lucide à la même place dans ICONS, et relancer :
#     npm pack lucide-static && tar xzf lucide-static-*.tgz
#     pip install fonttools
#     python Engine/tools/MakeIconFont.py package/font/lucide.ttf package/font/codepoints.json
import json
import sys
from pathlib import Path

from fontTools import subset
from fontTools.ttLib import TTFont

# Dans l'ordre de Flux::UI::Icon, None compris (aucun glyphe).
ICONS = [
    None,                    # None
    "folder",                # Folder
    "file",                  # File
    "clapperboard",          # Scene
    "box",                   # Cube
    "box",                   # Model
    "package",               # Prefab
    "user",                  # Character
    "rocket",                # Ship
    "square-dashed",         # Collider
    "armchair",              # Seat
    "type",                  # Text
    "image",                 # Image
    "door-open",             # SceneChange
    "lightbulb",             # Light
    "volume-2",              # Sound
    "sparkles",              # Sky
    "earth",                 # Planet
    "puzzle",                # Component
    "circle-dashed",         # Empty
    "app-window",            # Window
    "square",                # Frame
    "rectangle-horizontal",  # Button
    "square-check",          # Checkbox
    "sliders-horizontal",    # Slider
    "battery-medium",        # ProgressBar
    "panels-top-left",       # Tabs
    "scroll-text",           # ScrollArea
    "square-chevron-down",   # Dropdown
    "play",                  # Play
    "pause",                 # Pause
    "square",                # Stop
    "plus",                  # Plus
    "camera",                # Camera
    "sliders-vertical",      # Inspector
    "package-plus",          # Place
    "folder-open",           # Content
    "search",                # Search
    "terminal",              # Console
    "save",                  # Save
    "undo-2",                # Undo
    "redo-2",                # Redo
    "move",                  # Move
    "rotate-cw",             # Rotate
    "scaling",               # Scale
    "settings",              # Settings
    "arrow-up",              # Up
    "grid-3x3",              # Grid
    "arrow-down-to-line",    # DropToGround
    "info",                  # Info
    "triangle-alert",        # Warning
    "circle-x",              # Error
    "tree-pine",             # Tree
    "trees",                 # Biome
    "mountain",              # Mountain
    "layers",                # Ground
    "thermometer",           # Thermometer
    "waves",                 # Wave
    "wind",                  # Atmosphere
    "cloud",                 # Cloud
    "orbit",                 # Orbit
    "monitor",               # Monitor
    "keyboard",              # Keyboard
    "ellipsis-vertical",     # More
    "rotate-ccw",            # Reset
    "copy",                  # Copy
    "clipboard-paste",       # Paste
    "trash-2",               # Trash
    "eye",                   # Eye
    "eye-off",               # EyeOff
    "list-filter",           # Filter
    "code",                  # Code
    "hammer",                # Build
    "list",                  # List
    "circle-dot",            # Crater
    "droplets",              # Erosion
    "flask-conical",         # Experiment
    "workflow",              # Graph
]

FIRST = 0xE000


def main():
    source, codepointsPath = Path(sys.argv[1]), Path(sys.argv[2])
    output = Path(__file__).resolve().parents[1] / "assets" / "fonts" / "Icons.ttf"
    codepoints = json.loads(codepointsPath.read_text())
    font = TTFont(source)
    for tag in ("GSUB", "GPOS"):  # ligatures inutiles ici (et la table GSUB de Lucide ne se relit pas)
        if tag in font:
            del font[tag]
    cmap = font.getBestCmap()
    wanted = {i: cmap[codepoints[name]] for i, name in enumerate(ICONS) if name}

    options = subset.Options()
    options.glyph_names = True
    options.notdef_outline = False
    options.layout_features = []
    options.name_IDs = ["*"]
    subsetter = subset.Subsetter(options)
    subsetter.populate(glyphs=sorted(set(wanted.values())))
    subsetter.subset(font)

    for table in font["cmap"].tables:
        table.cmap = {FIRST + i: glyph for i, glyph in wanted.items()}
    font["cmap"].tables = [t for t in font["cmap"].tables if t.format == 4]
    font.save(output)
    print(f"{output} : {len(wanted)} icônes")


if __name__ == "__main__":
    main()
