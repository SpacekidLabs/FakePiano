"""FakePiano GUI backdrop, player's view: seated at the keys, looking down.

Stylised and clean: flat paper/ink colours, Freestyle ink outlines, one soft
light. The plain upper panel is left empty for the editor's controls.

    blender -b -P Tools/gui-render/fakepiano_player.py -- out.png [samples] [w] [h] [mode] [keys.h]

mode: 'base' (all keys up, whole window), 'white' (white keys down) or
'black' (black keys down). The pressed modes render only the keyboard band
(the bottom KEY_BAND of the frame). In 'base' mode, keys.h gets the outline of
every visible key in editor points (half the render size), for the plugin.
"""

import math
import sys

import bpy
from bpy_extras.object_utils import world_to_camera_view
from mathutils import Vector

argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
OUT = argv[0] if argv else "/tmp/fakepiano_player.png"
SAMPLES = int(argv[1]) if len(argv) > 1 else 128
RES_X = int(argv[2]) if len(argv) > 2 else 1560
RES_Y = int(argv[3]) if len(argv) > 3 else 880
MODE = argv[4] if len(argv) > 4 else "base"
KEYS_H = argv[5] if len(argv) > 5 else None
KEY_BAND = 0.40      # bottom share of the frame that holds the keyboard
PRESS_ANGLE = math.radians(1.2)   # about 10 mm at the front of a white key
PIVOT = (0.20, 0.71)  # balance rail, behind the fallboard

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene


def srgb(h):
    """'#rrggbb' -> linear RGB, so the render lands on the UI's hex colours."""
    out = []
    for i in (1, 3, 5):
        c = int(h[i:i + 2], 16) / 255
        out.append(c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4)
    return tuple(out)


def mat(name, hexcol, rough=0.7, coat=0.0):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    b = m.node_tree.nodes["Principled BSDF"]
    b.inputs["Base Color"].default_value = (*srgb(hexcol), 1)
    b.inputs["Roughness"].default_value = rough
    b.inputs["Coat Weight"].default_value = coat
    b.inputs["Specular IOR Level"].default_value = 0.3
    return m


CASE = mat("case", "#e4ddcc", 0.8)          # paper, a shade under the UI panels
CASE_DARK = mat("case_dark", "#d6cdb8", 0.8)
WHITE = mat("white_key", "#fbf9f3", 0.55)
BLACK = mat("black_key", "#1d1d1b", 0.35, coat=0.3)
FELT = mat("felt", "#c4501f", 1.0)          # the one accent colour


def box(name, x0, x1, y0, y1, z0, z1, m, bevel=0.003, segs=3):
    bpy.ops.mesh.primitive_cube_add(
        size=1, location=((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2))
    o = bpy.context.active_object
    o.name = name
    o.scale = (x1 - x0, y1 - y0, z1 - z0)
    bpy.ops.object.transform_apply(scale=True)
    if bevel:
        bv = o.modifiers.new("bevel", "BEVEL")
        bv.width = bevel
        bv.segments = segs
        bv.limit_method = "ANGLE"
    o.data.materials.append(m)
    bpy.ops.object.shade_smooth()
    return o


KEY_Z = 0.735
KB_HALF = 0.611
WHITE_W = (2 * KB_HALF) / 52
GAP = 0.0012
KEY_FRONT, KEY_BACK = -0.285, -0.125

# keyboard: 88 keys, MIDI 21 (A0) to 108 (C8)
keys = []   # (midi, is_black, object)
white_index = 0
for midi in range(21, 109):
    if midi % 12 in (1, 3, 6, 8, 10):
        xc = -KB_HALF + white_index * WHITE_W    # on the line before the next white key
        o = box(f"k{midi}", xc - 0.0068, xc + 0.0068, KEY_BACK - 0.095, KEY_BACK,
                KEY_Z - 0.004, KEY_Z + 0.013, BLACK, 0.0025, 3)
        keys.append((midi, True, o))
    else:
        x0 = -KB_HALF + white_index * WHITE_W + GAP / 2
        o = box(f"k{midi}", x0, x0 + WHITE_W - GAP, KEY_FRONT, KEY_BACK, KEY_Z - 0.022, KEY_Z,
                WHITE, 0.0018, 2)
        keys.append((midi, False, o))
        white_index += 1


def press(o):
    """Tilt a key down about the balance rail behind it."""
    from mathutils import Matrix
    p = Vector((0.0, PIVOT[0], PIVOT[1]))
    o.matrix_world = (Matrix.Translation(p) @ Matrix.Rotation(PRESS_ANGLE, 4, "X")
                      @ Matrix.Translation(-p) @ o.matrix_world)


# case around the keys, kept to a few clean planes
box("keyslip", -0.75, 0.75, -0.300, -0.287, KEY_Z - 0.06, KEY_Z - 0.012, CASE, 0.003)
box("keybed", -0.75, 0.75, -0.29, 0.0, 0.62, KEY_Z - 0.022, CASE_DARK, 0.0)
box("felt", -KB_HALF, KB_HALF, -0.125, -0.113, KEY_Z - 0.01, KEY_Z + 0.002, FELT, 0.0)
box("fallboard", -0.75, 0.75, -0.113, -0.03, KEY_Z - 0.005, KEY_Z + 0.075, CASE, 0.010, 4)
box("panel", -0.75, 0.75, -0.035, 0.0, KEY_Z + 0.075, KEY_Z + 0.60, CASE, 0.004)
for s in (-1, 1):  # cheeks, only at the far ends of the frame
    a, b = (KB_HALF + 0.004, 0.75) if s > 0 else (-0.75, -KB_HALF - 0.004)
    box(f"cheek{s}", a, b, -0.305, 0.0, 0.64, KEY_Z + 0.045, CASE, 0.008)

# light: one big soft source above the player, plus a bright paper world
bpy.ops.object.light_add(type="AREA", location=(0.25, -0.9, 2.1))
key = bpy.context.active_object
key.data.size = 2.5
key.data.energy = 45
key.rotation_euler = (math.radians(25), math.radians(5), 0)
world = bpy.data.worlds.new("world")
scene.world = world
world.use_nodes = True
bg = world.node_tree.nodes["Background"]
bg.inputs["Color"].default_value = (*srgb("#f2eee4"), 1)
bg.inputs["Strength"].default_value = 0.55

# camera: player's eyes, looking down at middle C
cam_data = bpy.data.cameras.new("cam")
cam_data.lens = 34
cam = bpy.data.objects.new("cam", cam_data)
scene.collection.objects.link(cam)
scene.camera = cam
cam.location = (0.0, -0.76, KEY_Z + 0.58)
cam.rotation_euler = (math.radians(90 - 37), 0, 0)

# ink outlines
scene.render.use_freestyle = True
scene.render.line_thickness_mode = "ABSOLUTE"
scene.render.line_thickness = 3.0 * RES_X / 1560
vl = scene.view_layers[0]
vl.use_freestyle = True
ls = vl.freestyle_settings.linesets[0] if vl.freestyle_settings.linesets else \
    vl.freestyle_settings.linesets.new("ink")
ls.select_by_visibility = True
ls.select_by_edge_types = True
ls.select_silhouette = True
ls.select_border = True
ls.select_crease = True
if ls.linestyle is None:
    ls.linestyle = bpy.data.linestyles.new("ink")
ls.linestyle.color = srgb("#1d1d1b")
ls.linestyle.thickness = 1.0
vl.freestyle_settings.crease_angle = math.radians(140)

scene.render.engine = "CYCLES"
scene.cycles.samples = SAMPLES
scene.cycles.use_denoising = True
try:
    prefs = bpy.context.preferences.addons["cycles"].preferences
    prefs.compute_device_type = "METAL"
    prefs.get_devices()
    for d in prefs.devices:
        d.use = True
    scene.cycles.device = "GPU"
except Exception as e:
    print("GPU not available:", e)
scene.view_settings.view_transform = "Standard"   # keep the hex colours true
scene.render.resolution_x = RES_X
scene.render.resolution_y = RES_Y
scene.render.image_settings.file_format = "PNG"


def hull(points):
    pts = sorted(set(points))
    if len(pts) < 3:
        return pts
    def cross(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])
    lower, upper = [], []
    for pt in pts:
        while len(lower) >= 2 and cross(lower[-2], lower[-1], pt) <= 0:
            lower.pop()
        lower.append(pt)
    for pt in reversed(pts):
        while len(upper) >= 2 and cross(upper[-2], upper[-1], pt) <= 0:
            upper.pop()
        upper.append(pt)
    return lower[:-1] + upper[:-1]


def outline(o, black, states=(0, 1)):
    """Key outline in editor points, up and pressed together (or only the given states)."""
    m = o.matrix_world.copy()
    verts = [v.co for v in o.data.vertices]
    if not black:   # top face and the front edge; the rest is hidden by the neighbours
        top = max(v.z for v in verts)
        front = min(v.y for v in verts)
        verts = [v for v in verts if abs(v.z - top) < 1e-6 or abs(v.y - front) < 1e-6]
    pts = []
    for state in states:
        if state:
            press(o)
        bpy.context.view_layer.update()
        for v in verts:
            c = world_to_camera_view(scene, cam, o.matrix_world @ v)
            pts.append((round(c.x * RES_X / 2, 2), round((1 - c.y) * RES_Y / 2, 2)))
    o.matrix_world = m
    return hull(pts)


def pressed_top(o):
    """Top face of the key when pressed, in editor points (where the tint goes)."""
    m = o.matrix_world.copy()
    press(o)
    bpy.context.view_layer.update()
    top = max(v.co.z for v in o.data.vertices)
    pts = []
    for v in o.data.vertices:
        if abs(v.co.z - top) < 1e-6:
            c = world_to_camera_view(scene, cam, o.matrix_world @ v.co)
            pts.append((round(c.x * RES_X / 2, 2), round((1 - c.y) * RES_Y / 2, 2)))
    o.matrix_world = m
    bpy.context.view_layer.update()
    return hull(pts)


bpy.context.view_layer.update()   # camera matrices must be current before projecting

if MODE == "base" and KEYS_H:
    rows = []
    for midi, black, o in keys:
        poly = outline(o, black)
        xs = [p[0] for p in poly]
        if max(xs) < 0 or min(xs) > RES_X / 2:
            continue
        top = pressed_top(o)
        up = outline(o, black, (0,))
        pts = ", ".join(f"{{ {x:.2f}f, {y:.2f}f }}" for x, y in poly)
        tops = ", ".join(f"{{ {x:.2f}f, {y:.2f}f }}" for x, y in top)
        ups = ", ".join(f"{{ {x:.2f}f, {y:.2f}f }}" for x, y in up)
        rows.append(f"    {{ {midi}, {'true' if black else 'false'}, {len(poly)}, {{ {pts} }},"
                    f" {len(top)}, {{ {tops} }}, {len(up)}, {{ {ups} }} }},")
    with open(KEYS_H, "w") as f:
        f.write("// Generated by Tools/gui-render/fakepiano_player.py. Do not edit.\n"
                "// Outline of every visible key in the editor backdrop, in editor points\n"
                f"// ({RES_X // 2} x {RES_Y // 2}), covering the key both up and pressed.\n"
                "#pragma once\n\nnamespace fakepiano::ui\n{\n"
                "// outline: the key up and pressed (clicks, clipping); top: its pressed top face (tint);\n"
                "// up: the key at rest only\n"
                "struct KeyShape { int midi; bool black; int count; float points[16][2];\n"
                "                  int topCount; float top[8][2]; int upCount; float up[16][2]; };\n\n"
                f"inline constexpr float keyBandTop = {RES_Y / 2 * (1 - KEY_BAND):.1f}f;\n"
                f"inline constexpr KeyShape keyShapes[] = {{\n" + "\n".join(rows) + "\n};\n}\n")
    print("wrote", KEYS_H, len(rows), "keys")

if MODE in ("white", "black"):
    for midi, black, o in keys:
        if black == (MODE == "black"):
            press(o)
    scene.render.use_border = True
    scene.render.use_crop_to_border = True
    scene.render.border_min_x, scene.render.border_max_x = 0.0, 1.0
    scene.render.border_min_y, scene.render.border_max_y = 0.0, KEY_BAND

scene.render.filepath = OUT
bpy.ops.render.render(write_still=True)
print("wrote", OUT)
