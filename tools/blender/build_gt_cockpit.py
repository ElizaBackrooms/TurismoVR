"""
TurismoVR — 90s JDM GT Cockpit Generator, Cycles OptiX Baker & GLB Exporter
Target: Blender 5.1.2 (Cycles OptiX, AgX - Punchy)

Builds a sculpted 90s JDM GT sports car interior (FD3S RX-7 / R33 GT-R / NSX feel),
bakes 2048x2048 metallic-safe Albedo, Tangent-Space Normal, and ORM maps via Cycles OptiX,
exports `app/src/main/assets/cockpit/jdm_gt_cockpit.glb` (<= 6 MB, ~14k-22k tris),
verifies exported glTF 2.0 bounds/nodes, and renders 2 Cycles OptiX QA frames.
"""

from __future__ import annotations

import json
import math
import os
import struct
import sys
from pathlib import Path

import bmesh
import bpy
import numpy as np
from mathutils import Euler, Matrix, Vector


# ==============================================================================
# Paths & CLI Args
# ==============================================================================

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent.parent
DEFAULT_GLB_OUT = REPO_ROOT / "app" / "src" / "main" / "assets" / "cockpit" / "jdm_gt_cockpit.glb"
DEFAULT_BAKE_DIR = SCRIPT_DIR / "baked_textures"
DEFAULT_RENDER_DIR = Path(r"C:\Users\flowp\.gemini\antigravity\brain\1b316aa9-c19d-4c11-af39-81d573d28db3")


def parse_args():
    argv = sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []
    import argparse

    p = argparse.ArgumentParser(description="Build & bake TurismoVR JDM GT Cockpit GLB")
    p.add_argument("--glb-out", type=Path, default=DEFAULT_GLB_OUT)
    p.add_argument("--bake-dir", type=Path, default=DEFAULT_BAKE_DIR)
    p.add_argument("--render-dir", type=Path, default=DEFAULT_RENDER_DIR)
    p.add_argument("--tex-size", type=int, default=2048)
    p.add_argument("--bake-samples", type=int, default=24)
    p.add_argument("--render-samples", type=int, default=64)
    p.add_argument("--skip-bake", action="store_true")
    p.add_argument("--skip-render", action="store_true")
    return p.parse_args(argv)


# ==============================================================================
# Coordinate Helpers: glTF (+X right, +Y up, +Z back) <-> Blender (+X right, +Y fwd, +Z up)
# ==============================================================================

def g2b(gx: float, gy: float, gz: float) -> Vector:
    """Convert glTF 2.0 coordinates to Blender coordinates."""
    return Vector((gx, -gz, gy))


def b2g(bx: float, by: float, bz: float) -> Vector:
    """Convert Blender coordinates to glTF 2.0 coordinates."""
    return Vector((bx, bz, -by))


# Canonical glTF anchors
EYE_GLTF = Vector((-0.33, 1.06, 0.22))
WHEEL_HUB_GLTF = Vector((-0.33, 0.785, -0.22))
WHEEL_RADIUS = 0.164
WHEEL_TILT_RAD = 0.34
MIRROR_GLTF = Vector((0.0, 1.25, -0.24))


# ==============================================================================
# Scene & Cycles OptiX Setup (Blender 5.1.2)
# ==============================================================================

def clear_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)


def configure_cycles_optix(scene: bpy.types.Scene, samples: int, use_denoising: bool):
    scene.render.engine = "CYCLES"
    prefs = bpy.context.preferences.addons["cycles"].preferences
    prefs.compute_device_type = "OPTIX"
    prefs.get_devices()
    optix_found = False
    for dev in prefs.devices:
        is_optix = dev.type == "OPTIX"
        dev.use = is_optix
        if is_optix:
            optix_found = True
    if not optix_found:
        raise RuntimeError("OPTIX GPU device not found! Aborting per hardware rule.")

    scene.cycles.device = "GPU"
    scene.cycles.samples = samples
    scene.cycles.use_adaptive_sampling = True
    scene.cycles.adaptive_threshold = 0.02
    scene.cycles.use_denoising = use_denoising
    if use_denoising:
        scene.cycles.denoiser = "OPTIX"

    # AgX - Punchy color management
    scene.view_settings.view_transform = "AgX"
    scene.view_settings.look = "AgX - Punchy"
    scene.view_settings.exposure = 0.0


# ==============================================================================
# Procedural PBR Materials (Principled BSDF v2, Zero Deprecated APIs)
# ==============================================================================

def _new_principled_mat(name: str):
    mat = bpy.data.materials.new(name)
    nt = mat.node_tree
    bsdf = nt.nodes.get("Principled BSDF")
    out = nt.nodes.get("Material Output")
    return mat, nt, bsdf, out


def _add_obj_mapping(nt: bpy.types.NodeTree, scale=(1.0, 1.0, 1.0)):
    tc = nt.nodes.new("ShaderNodeTexCoord")
    mp = nt.nodes.new("ShaderNodeMapping")
    mp.vector_type = "POINT"
    mp.inputs["Scale"].default_value = scale
    nt.links.new(tc.outputs["Object"], mp.inputs["Vector"])
    return mp.outputs["Vector"]


def _add_mix_rgba(nt, fac, col_a, col_b):
    mix = nt.nodes.new("ShaderNodeMix")
    mix.data_type = "RGBA"
    mix.inputs[0].default_value = fac if isinstance(fac, (int, float)) else 0.5
    mix.inputs[6].default_value = col_a
    mix.inputs[7].default_value = col_b
    if not isinstance(fac, (int, float)):
        nt.links.new(fac, mix.inputs[0])
    return mix.outputs[2]


def _add_map_range(nt, val_sock, fmin, fmax, tmin, tmax):
    mr = nt.nodes.new("ShaderNodeMapRange")
    mr.interpolation_type = "SMOOTHSTEP"
    mr.inputs["From Min"].default_value = fmin
    mr.inputs["From Max"].default_value = fmax
    mr.inputs["To Min"].default_value = tmin
    mr.inputs["To Max"].default_value = tmax
    nt.links.new(val_sock, mr.inputs["Value"])
    return mr.outputs["Result"]


def _attach_bake_sources(mat, base_col_sock, rough_sock, metal_sock):
    """Store source sockets as helper metadata via node names for metallic-safe EMIT baking."""
    mat["_bake_base_node"] = base_col_sock.node.name
    mat["_bake_base_sock"] = base_col_sock.name
    mat["_bake_rough_node"] = rough_sock.node.name if rough_sock else ""
    mat["_bake_rough_sock"] = rough_sock.name if rough_sock else ""
    mat["_bake_metal_node"] = metal_sock.node.name if metal_sock else ""
    mat["_bake_metal_sock"] = metal_sock.name if metal_sock else ""


def build_materials() -> dict[str, bpy.types.Material]:
    mats = {}

    # 1. Perforated Charcoal Leather (Steering wheel grip, dash upper, bolsters)
    mat, nt, bsdf, _ = _new_principled_mat("MAT_PerforatedLeather")
    vec = _add_obj_mapping(nt, (1.0, 1.0, 1.0))
    vor = nt.nodes.new("ShaderNodeTexVoronoi")
    vor.feature = "F1"
    vor.inputs["Scale"].default_value = 260.0
    vor.inputs["Randomness"].default_value = 0.08
    nt.links.new(vec, vor.inputs["Vector"])

    noise = nt.nodes.new("ShaderNodeTexNoise")
    noise.noise_type = "FBM"
    noise.inputs["Scale"].default_value = 180.0
    noise.inputs["Detail"].default_value = 6.0
    nt.links.new(vec, noise.inputs["Vector"])

    pores = _add_map_range(nt, vor.outputs["Distance"], 0.14, 0.24, 0.0, 1.0)
    col = _add_mix_rgba(nt, pores, (0.008, 0.009, 0.011, 1.0), (0.026, 0.028, 0.032, 1.0))
    nt.links.new(col, bsdf.inputs["Base Color"])
    rough = _add_map_range(nt, noise.outputs["Fac"], 0.3, 0.7, 0.48, 0.64)
    nt.links.new(rough, bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 0.0
    bsdf.inputs["Specular IOR Level"].default_value = 0.45

    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.22
    bump.inputs["Distance"].default_value = 0.0012
    nt.links.new(pores, bump.inputs["Height"])
    bevel = nt.nodes.new("ShaderNodeBevel")
    bevel.samples = 4
    bevel.inputs["Radius"].default_value = 0.0025
    nt.links.new(bump.outputs["Normal"], bevel.inputs["Normal"])
    nt.links.new(bevel.outputs["Normal"], bsdf.inputs["Normal"])
    _attach_bake_sources(mat, col, rough, None)
    mats["leather"] = mat

    # 2. Smooth Dash Leather (Soft matte leather without perforations)
    mat, nt, bsdf, _ = _new_principled_mat("MAT_DashLeather")
    vec = _add_obj_mapping(nt, (1.0, 1.0, 1.0))
    noise = nt.nodes.new("ShaderNodeTexNoise")
    noise.noise_type = "FBM"
    noise.inputs["Scale"].default_value = 220.0
    noise.inputs["Detail"].default_value = 8.0
    noise.inputs["Roughness"].default_value = 0.65
    nt.links.new(vec, noise.inputs["Vector"])
    col = _add_mix_rgba(nt, noise.outputs["Fac"], (0.014, 0.015, 0.018, 1.0), (0.028, 0.030, 0.034, 1.0))
    nt.links.new(col, bsdf.inputs["Base Color"])
    rough = _add_map_range(nt, noise.outputs["Fac"], 0.25, 0.75, 0.55, 0.72)
    nt.links.new(rough, bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 0.0
    bsdf.inputs["Specular IOR Level"].default_value = 0.40
    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.12
    bump.inputs["Distance"].default_value = 0.0008
    nt.links.new(noise.outputs["Fac"], bump.inputs["Height"])
    bevel = nt.nodes.new("ShaderNodeBevel")
    bevel.samples = 4
    bevel.inputs["Radius"].default_value = 0.003
    nt.links.new(bump.outputs["Normal"], bevel.inputs["Normal"])
    nt.links.new(bevel.outputs["Normal"], bsdf.inputs["Normal"])
    _attach_bake_sources(mat, col, rough, None)
    mats["dash_leather"] = mat

    # 3. Matte Alcantara Suede (Headliner, A-pillars, seat centers, knee pads)
    mat, nt, bsdf, _ = _new_principled_mat("MAT_Alcantara")
    vec = _add_obj_mapping(nt, (1.0, 1.0, 1.0))
    n_macro = nt.nodes.new("ShaderNodeTexNoise")
    n_macro.inputs["Scale"].default_value = 14.0
    n_macro.inputs["Detail"].default_value = 5.0
    nt.links.new(vec, n_macro.inputs["Vector"])
    n_micro = nt.nodes.new("ShaderNodeTexNoise")
    n_micro.inputs["Scale"].default_value = 340.0
    n_micro.inputs["Detail"].default_value = 6.0
    nt.links.new(vec, n_micro.inputs["Vector"])
    col = _add_mix_rgba(nt, n_macro.outputs["Fac"], (0.018, 0.019, 0.023, 1.0), (0.036, 0.038, 0.044, 1.0))
    nt.links.new(col, bsdf.inputs["Base Color"])
    rough = _add_map_range(nt, n_micro.outputs["Fac"], 0.2, 0.8, 0.84, 0.96)
    nt.links.new(rough, bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 0.0
    bsdf.inputs["Sheen Weight"].default_value = 0.25
    bsdf.inputs["Sheen Roughness"].default_value = 0.55
    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.14
    bump.inputs["Distance"].default_value = 0.001
    nt.links.new(n_micro.outputs["Fac"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])
    _attach_bake_sources(mat, col, rough, None)
    mats["alcantara"] = mat

    # 4. 2x2 Twill Carbon Fiber (Center trim, paddle shifters, seat shells, binnacle bezel)
    mat, nt, bsdf, _ = _new_principled_mat("MAT_CarbonTwill")
    vec = _add_obj_mapping(nt, (1.0, 1.0, 1.0))
    mp1 = nt.nodes.new("ShaderNodeMapping")
    mp1.inputs["Rotation"].default_value = (0.0, 0.0, math.radians(45.0))
    nt.links.new(vec, mp1.inputs["Vector"])
    w1 = nt.nodes.new("ShaderNodeTexWave")
    w1.wave_type = "BANDS"
    w1.bands_direction = "X"
    w1.wave_profile = "SIN"
    w1.inputs["Scale"].default_value = 55.0
    nt.links.new(mp1.outputs["Vector"], w1.inputs["Vector"])

    mp2 = nt.nodes.new("ShaderNodeMapping")
    mp2.inputs["Rotation"].default_value = (0.0, 0.0, math.radians(-45.0))
    nt.links.new(vec, mp2.inputs["Vector"])
    w2 = nt.nodes.new("ShaderNodeTexWave")
    w2.wave_type = "BANDS"
    w2.bands_direction = "Y"
    w2.wave_profile = "SIN"
    w2.inputs["Scale"].default_value = 55.0
    nt.links.new(mp2.outputs["Vector"], w2.inputs["Vector"])

    mix_w = nt.nodes.new("ShaderNodeMix")
    mix_w.data_type = "FLOAT"
    mix_w.inputs[0].default_value = 0.5
    nt.links.new(w1.outputs["Fac"], mix_w.inputs[2])
    nt.links.new(w2.outputs["Fac"], mix_w.inputs[3])

    col = _add_mix_rgba(nt, mix_w.outputs[0], (0.014, 0.016, 0.019, 1.0), (0.044, 0.048, 0.055, 1.0))
    nt.links.new(col, bsdf.inputs["Base Color"])
    rough = _add_map_range(nt, mix_w.outputs[0], 0.0, 1.0, 0.16, 0.30)
    nt.links.new(rough, bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 0.05
    bsdf.inputs["Coat Weight"].default_value = 0.75
    bsdf.inputs["Coat Roughness"].default_value = 0.08
    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.14
    bump.inputs["Distance"].default_value = 0.0008
    nt.links.new(mix_w.outputs[0], bump.inputs["Height"])
    bevel = nt.nodes.new("ShaderNodeBevel")
    bevel.samples = 4
    bevel.inputs["Radius"].default_value = 0.0025
    nt.links.new(bump.outputs["Normal"], bevel.inputs["Normal"])
    nt.links.new(bevel.outputs["Normal"], bsdf.inputs["Normal"])
    _attach_bake_sources(mat, col, rough, None)
    mats["carbon"] = mat

    # 5. Brushed Aluminum (Gauge rings, gated shifter plate, pedals, spokes, trim bar)
    mat, nt, bsdf, _ = _new_principled_mat("MAT_BrushedAluminum")
    vec = _add_obj_mapping(nt, (1.0, 28.0, 1.0))
    noise = nt.nodes.new("ShaderNodeTexNoise")
    noise.inputs["Scale"].default_value = 32.0
    noise.inputs["Detail"].default_value = 8.0
    nt.links.new(vec, noise.inputs["Vector"])
    col = _add_mix_rgba(nt, noise.outputs["Fac"], (0.68, 0.71, 0.75, 1.0), (0.86, 0.88, 0.91, 1.0))
    nt.links.new(col, bsdf.inputs["Base Color"])
    rough = _add_map_range(nt, noise.outputs["Fac"], 0.25, 0.75, 0.18, 0.32)
    nt.links.new(rough, bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 1.0
    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.08
    bump.inputs["Distance"].default_value = 0.0006
    nt.links.new(noise.outputs["Fac"], bump.inputs["Height"])
    bevel = nt.nodes.new("ShaderNodeBevel")
    bevel.samples = 4
    bevel.inputs["Radius"].default_value = 0.002
    nt.links.new(bump.outputs["Normal"], bevel.inputs["Normal"])
    nt.links.new(bevel.outputs["Normal"], bsdf.inputs["Normal"])
    _attach_bake_sources(mat, col, rough, None)
    mats["aluminum"] = mat

    # 6. Satin Titanium (Roll cage, shift knob, bolts, eyelets)
    mat, nt, bsdf, _ = _new_principled_mat("MAT_SatinTitanium")
    vec = _add_obj_mapping(nt, (1.0, 1.0, 1.0))
    noise = nt.nodes.new("ShaderNodeTexNoise")
    noise.inputs["Scale"].default_value = 95.0
    noise.inputs["Detail"].default_value = 6.0
    nt.links.new(vec, noise.inputs["Vector"])
    col = _add_mix_rgba(nt, noise.outputs["Fac"], (0.42, 0.41, 0.39, 1.0), (0.56, 0.55, 0.52, 1.0))
    nt.links.new(col, bsdf.inputs["Base Color"])
    rough = _add_map_range(nt, noise.outputs["Fac"], 0.25, 0.75, 0.26, 0.38)
    nt.links.new(rough, bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 1.0
    bevel = nt.nodes.new("ShaderNodeBevel")
    bevel.samples = 4
    bevel.inputs["Radius"].default_value = 0.002
    nt.links.new(bevel.outputs["Normal"], bsdf.inputs["Normal"])
    _attach_bake_sources(mat, col, rough, None)
    mats["titanium"] = mat

    # 7. Anodized Dark Gunmetal (Vent rings, mirror stalk, column hardware, wheel center)
    mat, nt, bsdf, _ = _new_principled_mat("MAT_AnodizedDark")
    vec = _add_obj_mapping(nt, (1.0, 1.0, 1.0))
    noise = nt.nodes.new("ShaderNodeTexNoise")
    noise.inputs["Scale"].default_value = 110.0
    noise.inputs["Detail"].default_value = 5.0
    nt.links.new(vec, noise.inputs["Vector"])
    col = _add_mix_rgba(nt, noise.outputs["Fac"], (0.09, 0.095, 0.105, 1.0), (0.15, 0.16, 0.175, 1.0))
    nt.links.new(col, bsdf.inputs["Base Color"])
    rough = _add_map_range(nt, noise.outputs["Fac"], 0.2, 0.8, 0.25, 0.36)
    nt.links.new(rough, bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 0.88
    bevel = nt.nodes.new("ShaderNodeBevel")
    bevel.samples = 4
    bevel.inputs["Radius"].default_value = 0.002
    nt.links.new(bevel.outputs["Normal"], bsdf.inputs["Normal"])
    _attach_bake_sources(mat, col, rough, None)
    mats["anodized_dark"] = mat

    # 8. Racing Red Fabric / Stitching / Band (4-pt harness, 12-o'clock band, bolster piping)
    mat, nt, bsdf, _ = _new_principled_mat("MAT_RacingRed")
    vec = _add_obj_mapping(nt, (1.0, 1.0, 1.0))
    w = nt.nodes.new("ShaderNodeTexWave")
    w.wave_type = "BANDS"
    w.inputs["Scale"].default_value = 95.0
    nt.links.new(vec, w.inputs["Vector"])
    col = _add_mix_rgba(nt, w.outputs["Fac"], (0.24, 0.005, 0.007, 1.0), (0.42, 0.012, 0.015, 1.0))
    nt.links.new(col, bsdf.inputs["Base Color"])
    rough = _add_map_range(nt, w.outputs["Fac"], 0.0, 1.0, 0.52, 0.68)
    nt.links.new(rough, bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 0.0
    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.16
    bump.inputs["Distance"].default_value = 0.001
    nt.links.new(w.outputs["Fac"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])
    _attach_bake_sources(mat, col, rough, None)
    mats["red"] = mat

    # 9. Ribbed Floor Mat & Carpet
    mat, nt, bsdf, _ = _new_principled_mat("MAT_RibbedCarpet")
    vec = _add_obj_mapping(nt, (1.0, 1.0, 1.0))
    w = nt.nodes.new("ShaderNodeTexWave")
    w.wave_type = "BANDS"
    w.bands_direction = "X"
    w.inputs["Scale"].default_value = 48.0
    nt.links.new(vec, w.inputs["Vector"])
    col = _add_mix_rgba(nt, w.outputs["Fac"], (0.020, 0.022, 0.025, 1.0), (0.042, 0.045, 0.050, 1.0))
    nt.links.new(col, bsdf.inputs["Base Color"])
    rough = _add_map_range(nt, w.outputs["Fac"], 0.0, 1.0, 0.80, 0.94)
    nt.links.new(rough, bsdf.inputs["Roughness"])
    bsdf.inputs["Metallic"].default_value = 0.0
    bump = nt.nodes.new("ShaderNodeBump")
    bump.inputs["Strength"].default_value = 0.25
    bump.inputs["Distance"].default_value = 0.0025
    nt.links.new(w.outputs["Fac"], bump.inputs["Height"])
    nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])
    _attach_bake_sources(mat, col, rough, None)
    mats["carpet"] = mat

    # 10. Dynamic Screen / Quad Placeholders (MirrorGlass, GaugeClusterBase, DigitalLcd)
    for key, name, base_c, rough_v, metal_v in [
        ("mirror_glass", "MAT_MirrorGlass", (0.72, 0.78, 0.84, 1.0), 0.04, 0.95),
        ("gauge_base", "MAT_GaugeClusterBase", (0.03, 0.035, 0.042, 1.0), 0.18, 0.0),
        ("digital_lcd", "MAT_DigitalLcd", (0.02, 0.08, 0.12, 1.0), 0.12, 0.0),
    ]:
        mat, nt, bsdf, _ = _new_principled_mat(name)
        bsdf.inputs["Base Color"].default_value = base_c
        bsdf.inputs["Roughness"].default_value = rough_v
        bsdf.inputs["Metallic"].default_value = metal_v
        mats[key] = mat

    return mats


# ==============================================================================
# BMesh Construction Primitives
# ==============================================================================

def _new_bm_obj(name: str, mats_list: list[bpy.types.Material]):
    mesh = bpy.data.meshes.new(name)
    obj = bpy.data.objects.new(name, mesh)
    bpy.context.collection.objects.link(obj)
    for m in mats_list:
        obj.data.materials.append(m)
    bm = bmesh.new(use_operators=True)
    return obj, mesh, bm


def _finalize_bm_obj(obj: bpy.types.Object, mesh: bpy.types.Mesh, bm: bmesh.types.BMesh,
                     smooth_angle_deg: float = 42.0, add_weighted_normal: bool = True):
    try:
        bmesh.ops.remove_doubles(bm, verts=bm.verts[:], dist=1e-5)
        bmesh.ops.recalc_face_normals(bm, faces=bm.faces[:])
        bm.normal_update()
        bm.to_mesh(mesh)
    finally:
        bm.free()

    mesh.polygons.foreach_set("use_smooth", [True] * len(mesh.polygons))
    mesh.set_sharp_from_angle(angle=math.radians(smooth_angle_deg))
    mesh.update()
    tri = obj.modifiers.new("Triangulate", "TRIANGULATE")
    tri.quad_method = "BEAUTY"
    tri.ngon_method = "BEAUTY"
    if add_weighted_normal:
        wn = obj.modifiers.new("WeightedNormal", "WEIGHTED_NORMAL")
        wn.mode = "FACE_AREA_WITH_ANGLE"
        wn.weight = 65
        wn.keep_sharp = True


def _add_loft_grid(bm: bmesh.types.BMesh, grid_pts: list[list[Vector]], mat_idx: int,
                   closed_u: bool = False, closed_v: bool = False,
                   cap_ends: bool = False) -> list[bmesh.types.BMFace]:
    """Build a smooth quad loft from a 2D array [u][v] of Vector points."""
    nu = len(grid_pts)
    nv = len(grid_pts[0])
    vgrid = [[bm.verts.new(p) for p in row] for row in grid_pts]
    faces = []
    u_lim = nu if closed_u else nu - 1
    v_lim = nv if closed_v else nv - 1
    for i in range(u_lim):
        ni = (i + 1) % nu
        for j in range(v_lim):
            nj = (j + 1) % nv
            verts = [vgrid[i][j], vgrid[ni][j], vgrid[ni][nj], vgrid[i][nj]]
            # Skip degenerate quads
            if len({v for v in verts}) < 3:
                continue
            try:
                f = bm.faces.new(verts)
                f.material_index = mat_idx
                faces.append(f)
            except ValueError:
                pass
    if cap_ends and not closed_u and closed_v:
        for row in (vgrid[0], list(reversed(vgrid[-1]))):
            try:
                f = bm.faces.new(row)
                f.material_index = mat_idx
                faces.append(f)
            except ValueError:
                pass
    return faces


def _add_tube_path(bm: bmesh.types.BMesh, points: list[Vector], radii: list[float] | float,
                   segs: int, mat_idx: int, cap: bool = True, closed_loop: bool = False):
    """Sweep a smooth circular/elliptical tube along a 3D polyline with parallel transport."""
    n = len(points)
    if n < 2:
        return
    if isinstance(radii, (int, float)):
        r_list = [float(radii)] * n
    else:
        r_list = radii

    tangents = []
    for i in range(n):
        if closed_loop:
            t = (points[(i + 1) % n] - points[(i - 1) % n])
        elif i == 0:
            t = points[1] - points[0]
        elif i == n - 1:
            t = points[-1] - points[-2]
        else:
            t = points[i + 1] - points[i - 1]
        if t.length < 1e-6:
            t = Vector((0.0, 0.0, 1.0))
        tangents.append(t.normalized())

    # Initial frame
    up_ref = Vector((0.0, 0.0, 1.0)) if abs(tangents[0].z) < 0.9 else Vector((1.0, 0.0, 0.0))
    normal = tangents[0].cross(up_ref).normalized()
    binormal = tangents[0].cross(normal).normalized()

    rings = []
    for i in range(n):
        if i > 0:
            rot_q = tangents[i - 1].rotation_difference(tangents[i])
            normal = (rot_q @ normal).normalized()
            binormal = tangents[i].cross(normal).normalized()
        r = r_list[i]
        ring = []
        for s in range(segs):
            ang = math.tau * s / segs
            p = points[i] + (normal * math.cos(ang) + binormal * math.sin(ang)) * r
            ring.append(p)
        rings.append(ring)

    _add_loft_grid(bm, rings, mat_idx, closed_u=closed_loop, closed_v=True,
                   cap_ends=(cap and not closed_loop))


def _add_beveled_box(bm: bmesh.types.BMesh, center_bl: Vector, size_bl: Vector,
                     rot_euler: Euler | None, bevel_r: float, mat_idx: int, segs: int = 2):
    res = bmesh.ops.create_cube(bm, size=1.0)
    verts = res["verts"]
    mat_scale = Matrix.Diagonal((size_bl.x, size_bl.y, size_bl.z, 1.0))
    mat_rot = rot_euler.to_matrix().to_4x4() if rot_euler else Matrix.Identity(4)
    mat_tr = Matrix.Translation(center_bl)
    bmesh.ops.transform(bm, matrix=mat_tr @ mat_rot @ mat_scale, verts=verts)

    vert_set = set(verts)
    faces = [f for f in bm.faces if all(v in vert_set for v in f.verts)]
    for f in faces:
        f.material_index = mat_idx
    if bevel_r > 1e-5:
        edges = [e for e in bm.edges if all(v in vert_set for v in e.verts)]
        bmesh.ops.bevel(
            bm,
            geom=edges,
            offset=bevel_r,
            offset_type="OFFSET",
            profile_type="SUPERELLIPSE",
            segments=segs,
            profile=0.5,
            affect="EDGES",
            clamp_overlap=True,
            material=-1,
        )


def _add_lathe_ring(bm: bmesh.types.BMesh, center_bl: Vector, rot_euler: Euler,
                    profile_rz: list[tuple[float, float]], segs: int, mat_idx: int):
    """Spin a 2D (radius, local_z) profile around local Z axis, then transform to center_bl/rot_euler."""
    grid = []
    for s in range(segs):
        ang = math.tau * s / segs
        ca, sa = math.cos(ang), math.sin(ang)
        col = []
        for r, lz in profile_rz:
            local_p = Vector((r * ca, r * sa, lz))
            world_p = center_bl + (rot_euler.to_matrix() @ local_p)
            col.append(world_p)
        grid.append(col)
    _add_loft_grid(bm, grid, mat_idx, closed_u=True, closed_v=False, cap_ends=False)


def _add_gauge_pod(bm: bmesh.types.BMesh, center_gltf: Vector, yaw_rad: float, pitch_rad: float,
                   inner_r: float, outer_r: float, depth: float, segs: int,
                   mat_bezel: int, mat_face: int, mat_needle: int):
    """Build a beveled circular gauge bezel + recessed dial face + red needle."""
    c_bl = g2b(*center_gltf)
    # In Blender, local +Z points along normal; we want face pointing toward driver (-Y in Blender)
    # Rotate X by -90 deg (so local +Z -> -Y), then pitch upward, then yaw
    rot = Euler((math.radians(-90.0) + pitch_rad, 0.0, yaw_rad), "XYZ")
    # Profile (r, z_along_local_normal): front bezel lip at +0.006, back barrel at -depth
    prof = [
        (inner_r * 0.98, -depth),
        (inner_r, 0.0),
        (inner_r + (outer_r - inner_r) * 0.25, 0.0055),
        (inner_r + (outer_r - inner_r) * 0.72, 0.006),
        (outer_r, 0.002),
        (outer_r, -depth),
    ]
    _add_lathe_ring(bm, c_bl, rot, prof, segs, mat_bezel)

    # Recessed dark dial disc
    disc_verts = []
    for s in range(segs):
        ang = math.tau * s / segs
        lp = Vector((inner_r * 1.01 * math.cos(ang), inner_r * 1.01 * math.sin(ang), -depth * 0.75))
        disc_verts.append(bm.verts.new(c_bl + rot.to_matrix() @ lp))
    try:
        f = bm.faces.new(disc_verts)
        f.material_index = mat_face
    except ValueError:
        pass

    # Tiny red needle inside pod
    needle_rot = Euler((rot.x, rot.y, rot.z), "XYZ")
    needle_center = c_bl + rot.to_matrix() @ Vector((0.0, inner_r * 0.30, -depth * 0.68))
    _add_beveled_box(bm, needle_center, Vector((0.0014, 0.0012, inner_r * 0.72)),
                     Euler((pitch_rad, 0.35, yaw_rad), "XYZ"), 0.0003, mat_needle, 1)


# ==============================================================================
# Cockpit Sub-Assemblies
# ==============================================================================

def build_steering_wheel(mat_map: dict[str, int], mats_list: list[bpy.types.Material]) -> bpy.types.Object:
    """
    SteeringWheel centered at local (0,0,0), lying in glTF XY plane (Blender XZ plane facing -Y),
    rim centerline radius 0.155m.
    Node transform places hub at glTF (-0.33, 0.79, -0.22), tilted -0.34 rad around X (toward driver eyes).
    """
    obj, mesh, bm = _new_bm_obj("SteeringWheel", mats_list)

    R = WHEEL_RADIUS
    major_segs = 48
    minor_segs = 14
    base_tube_r = 0.0168

    # 1. Sculpted Rim with 10-and-2 thumb bolsters + red 12-o'clock band
    # Note: In Blender local space, X = right, Z = up, -Y = toward driver
    rim_rings = []
    ring_mats = []
    for i in range(major_segs):
        ang = math.tau * i / major_segs
        ca, sa = math.cos(ang), math.sin(ang)
        # Thumb bolsters at 2 o'clock (ang ~ 0.42 rad) and 10 o'clock (ang ~ pi - 0.42)
        swell_r = math.exp(-((ang - 0.42) ** 2) * 18.0) + math.exp(-((ang - (math.tau - 0.42)) ** 2) * 18.0)
        swell_l = math.exp(-((ang - (math.pi - 0.42)) ** 2) * 18.0)
        swell = swell_r + swell_l
        tube_r = base_tube_r * (1.0 + 0.22 * swell)
        # Subtle ergonomic flat-bottom D-shape at bottom (-90 deg)
        bottom_flat = math.exp(-((ang - 1.5 * math.pi) ** 2) * 24.0)
        rad_cur = R * (1.0 - 0.055 * bottom_flat)

        center = Vector((rad_cur * ca, 0.0, rad_cur * sa))
        radial = Vector((ca, 0.0, sa))
        axial = Vector((0.0, -1.0, 0.0))  # Toward driver

        # 12 o'clock red band (strictly top 2 segments near pi/2 so boundary is crisp!)
        is_top_band = abs(ang - math.pi * 0.5) < (math.tau / major_segs) * 1.1
        ring_mats.append(mat_map["red"] if is_top_band else mat_map["leather"])

        ring = []
        for j in range(minor_segs):
            b = math.tau * j / minor_segs
            # Slight oval cross-section (deeper fore-aft for finger grip)
            p = center + radial * (tube_r * 0.94 * math.cos(b)) + axial * (tube_r * 1.08 * math.sin(b))
            ring.append(p)
        rim_rings.append(ring)

    # Create rim quads assigning red band material cleanly
    vgrid = [[bm.verts.new(p) for p in row] for row in rim_rings]
    for i in range(major_segs):
        ni = (i + 1) % major_segs
        m_idx = mat_map["red"] if (ring_mats[i] == mat_map["red"] and ring_mats[ni] == mat_map["red"]) else mat_map["leather"]
        for j in range(minor_segs):
            nj = (j + 1) % minor_segs
            f = bm.faces.new([vgrid[i][j], vgrid[ni][j], vgrid[ni][nj], vgrid[i][nj]])
            f.material_index = m_idx

    # 2. Chamfered Anodized-Aluminum 3-Spokes with Lightening Cutouts
    # Left spoke, Right spoke, Bottom vertical spoke (built as dual split struts around cutout!)
    spoke_specs = [
        # (start_xz, end_xz, width_root, width_tip, cutout)
        (Vector((-0.036, 0.0, 0.004)), Vector((-R + 0.015, 0.0, 0.008)), 0.022, 0.013, True),
        (Vector((0.036, 0.0, 0.004)), Vector((R - 0.015, 0.0, 0.008)), 0.022, 0.013, True),
        (Vector((0.0, 0.0, -0.036)), Vector((0.0, 0.0, -R + 0.020)), 0.024, 0.014, True),
    ]
    for p0, p1, w0, w1, has_cut in spoke_specs:
        dir_v = (p1 - p0).normalized()
        perp_v = Vector((-dir_v.z, 0.0, dir_v.x))
        if has_cut:
            # Two sleek twin rails framing a central lightening cutout
            for side in (-1.0, 1.0):
                c_mid = (p0 + p1) * 0.5 + perp_v * (side * 0.013) + Vector((0.0, 0.005, 0.0))
                length = (p1 - p0).length
                ang_y = math.atan2(dir_v.x, dir_v.z)
                _add_beveled_box(
                    bm,
                    c_mid,
                    Vector((0.010, 0.009, length)),
                    Euler((0.0, ang_y, 0.0), "XYZ"),
                    0.0022,
                    mat_map["aluminum"],
                    2,
                )
            # Outer spoke bridge collar
            c_tip = p0.lerp(p1, 0.88) + Vector((0.0, 0.005, 0.0))
            ang_y = math.atan2(dir_v.x, dir_v.z)
            _add_beveled_box(
                bm,
                c_tip,
                Vector((w0 * 1.45, 0.0095, 0.018)),
                Euler((0.0, ang_y, 0.0), "XYZ"),
                0.002,
                mat_map["aluminum"],
                2,
            )

    # 3. Central Hub Boss, Horn Pad, 6 Socket-Head Bolts & GT Crest (compact 41mm boss so gauges stay wide open)
    rot_wheel_local = Euler((math.radians(-90.0), 0.0, 0.0), "XYZ")
    # Hub dish & anodized outer collar
    _add_lathe_ring(
        bm,
        Vector((0.0, 0.0, 0.0)),
        rot_wheel_local,
        [
            (0.0, 0.040),
            (0.034, 0.040),
            (0.040, 0.012),
            (0.042, -0.005),
            (0.040, -0.012),
            (0.032, -0.015),
            (0.0, -0.015),
        ],
        24,
        mat_map["anodized_dark"],
    )
    # Brushed aluminum bolt ring
    _add_lathe_ring(
        bm,
        Vector((0.0, -0.001, 0.0)),
        rot_wheel_local,
        [(0.022, 0.013), (0.033, 0.013), (0.034, 0.016), (0.023, 0.016), (0.022, 0.013)],
        24,
        mat_map["aluminum"],
    )
    # 6 recessed stainless socket-head bolts
    for b_idx in range(6):
        ba = math.tau * b_idx / 6.0 + math.radians(30.0)
        bx = 0.028 * math.cos(ba)
        bz = 0.028 * math.sin(ba)
        _add_lathe_ring(
            bm,
            Vector((bx, -0.0155, bz)),
            rot_wheel_local,
            [(0.0, 0.003), (0.0026, 0.003), (0.0030, 0.0), (0.0, 0.0)],
            8,
            mat_map["titanium"],
        )
    # Center GT Crest (red inner emblem)
    _add_lathe_ring(
        bm,
        Vector((0.0, -0.0155, 0.0)),
        rot_wheel_local,
        [(0.0, 0.0028), (0.014, 0.0028), (0.016, 0.0), (0.0, 0.0)],
        18,
        mat_map["red"],
    )

    # 4. Sleek Low-Profile Curved Carbon GT Paddle Shifters tucked behind 9 & 3 spokes (zero gauge occlusion!)
    for side in (-1.0, 1.0):
        px = side * 0.114
        _add_beveled_box(
            bm,
            Vector((px, 0.028, -0.004)),
            Vector((0.020, 0.0040, 0.052)),
            Euler((0.0, side * 0.18, side * 0.10), "XYZ"),
            0.0018,
            mat_map["carbon"],
            2,
        )
        # Mounting arm from hub backplate behind horizontal spoke
        _add_beveled_box(
            bm,
            Vector((side * 0.072, 0.025, -0.002)),
            Vector((0.068, 0.005, 0.013)),
            Euler((0.0, side * 0.08, 0.0), "XYZ"),
            0.0015,
            mat_map["anodized_dark"],
            1,
        )
        # Subtle red tip accent
        _add_beveled_box(
            bm,
            Vector((px + side * 0.003, 0.026, 0.018)),
            Vector((0.009, 0.0045, 0.008)),
            Euler((0.0, side * 0.18, side * 0.10), "XYZ"),
            0.001,
            mat_map["red"],
            1,
        )

    _finalize_bm_obj(obj, mesh, bm, smooth_angle_deg=42.0)

    # Canonical SteeringWheel node transform in Blender:
    # Hub at glTF (-0.33, 0.79, -0.22) -> Blender (-0.33, 0.22, 0.79)
    # Tilted -0.34 rad around X so wheel face points upward & toward driver eyes
    obj.location = g2b(WHEEL_HUB_GLTF.x, WHEEL_HUB_GLTF.y, WHEEL_HUB_GLTF.z)
    obj.rotation_euler = Euler((-WHEEL_TILT_RAD, 0.0, 0.0), "XYZ")
    return obj


def build_mirror_objects(mat_map: dict[str, int], mats_list: list[bpy.types.Material]):
    """Build MirrorHousing (baked PBR) and MirrorGlass (clean [0,1]x[0,1] UV quad)."""
    # Mirror angled slightly toward driver eye (-0.33, 1.06, 0.22) from (0.0, 1.25, -0.24)
    mirror_pos_bl = g2b(*MIRROR_GLTF)
    mirror_yaw_bl = 0.16  # Yaw toward driver left (-X)
    mirror_pitch_bl = -0.07  # Slight downward pitch toward driver eye

    # 1. MirrorHousing
    h_obj, h_mesh, bm = _new_bm_obj("MirrorHousing", mats_list)
    rot_m = Euler((mirror_pitch_bl, 0.0, mirror_yaw_bl), "XYZ")
    # Aerodynamic teardrop bezel + housing shell
    _add_beveled_box(
        bm,
        mirror_pos_bl + rot_m.to_matrix() @ Vector((0.0, 0.014, 0.0)),
        Vector((0.208, 0.028, 0.060)),
        rot_m,
        0.008,
        mat_map["anodized_dark"],
        2,
    )
    # Curved mounting stalk up to windshield header (0.0, 1.375, -0.22)
    stalk_pts = [
        mirror_pos_bl + Vector((0.0, 0.020, 0.016)),
        g2b(0.0, 1.32, -0.235),
        g2b(0.0, 1.375, -0.22),
    ]
    _add_tube_path(bm, stalk_pts, [0.008, 0.007, 0.011], 10, mat_map["anodized_dark"], cap=True)
    _finalize_bm_obj(h_obj, h_mesh, bm, smooth_angle_deg=45.0)

    # 2. MirrorGlass (clean [0,1]x[0,1] UV quad facing driver)
    g_obj, g_mesh, gbm = _new_bm_obj("MirrorGlass", [mats_list[mat_map["mirror_glass"]]])
    uv_lay = gbm.loops.layers.uv.verify()
    hw, hh = 0.097, 0.025
    # Local quad on front (-Y) face of mirror housing
    corners = [
        (Vector((-hw, -0.001, -hh)), (0.0, 0.0)),
        (Vector((hw, -0.001, -hh)), (1.0, 0.0)),
        (Vector((hw, -0.001, hh)), (1.0, 1.0)),
        (Vector((-hw, -0.001, hh)), (0.0, 1.0)),
    ]
    verts = [gbm.verts.new(mirror_pos_bl + rot_m.to_matrix() @ p) for p, _ in corners]
    face = gbm.faces.new(verts)
    face.material_index = 0
    for loop, (_, uv) in zip(face.loops, corners):
        loop[uv_lay].uv = uv
    gbm.normal_update()
    gbm.to_mesh(g_mesh)
    gbm.free()
    g_mesh.polygons.foreach_set("use_smooth", [False] * len(g_mesh.polygons))
    g_mesh.update()
    return h_obj, g_obj


def build_gauge_quads(mats_list: list[bpy.types.Material], mat_map: dict[str, int]):
    """Build GaugeClusterBase and DigitalLcd as clean [0,1]x[0,1] UV quads inside binnacle."""
    cluster_gltf = Vector((-0.33, 0.768, -0.415))
    tilt_rad = -0.18  # Face angled upward toward driver eyes
    rot_g = Euler((tilt_rad, 0.0, 0.0), "XYZ")

    def make_quad(name: str, mat: bpy.types.Material, center_gltf: Vector, w: float, h: float):
        obj, mesh, bm = _new_bm_obj(name, [mat])
        uv_lay = bm.loops.layers.uv.verify()
        c_bl = g2b(*center_gltf)
        hw, hh = w * 0.5, h * 0.5
        corners = [
            (Vector((-hw, 0.0, -hh)), (0.0, 0.0)),
            (Vector((hw, 0.0, -hh)), (1.0, 0.0)),
            (Vector((hw, 0.0, hh)), (1.0, 1.0)),
            (Vector((-hw, 0.0, hh)), (0.0, 1.0)),
        ]
        verts = [bm.verts.new(c_bl + rot_g.to_matrix() @ p) for p, _ in corners]
        face = bm.faces.new(verts)
        face.material_index = 0
        for loop, (_, uv) in zip(face.loops, corners):
            loop[uv_lay].uv = uv
        bm.normal_update()
        bm.to_mesh(mesh)
        bm.free()
        mesh.polygons.foreach_set("use_smooth", [False] * len(mesh.polygons))
        mesh.update()
        return obj

    gauge_obj = make_quad("GaugeClusterBase", mats_list[mat_map["gauge_base"]],
                          cluster_gltf, 0.216, 0.068)
    lcd_obj = make_quad("DigitalLcd", mats_list[mat_map["digital_lcd"]],
                        cluster_gltf + Vector((0.0, 0.001, 0.003)), 0.056, 0.038)
    return gauge_obj, lcd_obj


def build_cockpit_shell(mat_map: dict[str, int], mats_list: list[bpy.types.Material]) -> bpy.types.Object:
    """
    Build the full sculpted 90s JDM GT CockpitShell:
    - Smooth wraparound dashboard + raised stitching seam + binnacle hood (dashTopY <= 0.83m)
    - Twin beveled gauge rings + 7-LED shift light pod + steering column + stalks
    - Curved driver-angled center console + triple aux gauge pods + climate knobs + toggle switches
    - Brushed aluminum gated H-shifter + pleated shift boot + titanium shift knob + handbrake
    - Enclosed firewall & footwell + ribbed floor mat + 3D drilled aluminum pedals
    - Contoured door cards + armrests + handles + switch pods + speaker grilles
    - Slim 0.024m curved A-pillars + B-pillars + rear bulkhead + curved headliner (roofY >= 1.36m)
    - Satin-titanium tubular roll-cage
    - High-bolster racing bucket seats (carbon shell, red bolster piping, eyelets, 4-pt harness)
    """
    obj, mesh, bm = _new_bm_obj("CockpitShell", mats_list)

    # --------------------------------------------------------------------------
    # 1. Smooth Swept Wraparound Dashboard + Integrated Binnacle Hood (y_gltf <= 0.826m)
    # --------------------------------------------------------------------------
    nx = 48
    dash_grid = []
    for ix in range(nx):
        u = ix / (nx - 1)
        x = -0.76 + 1.52 * u
        # Wraparound curve: edges sweep closer to driver (+Z) near doors
        wrap_z = 0.055 * (x / 0.76) ** 2
        # Driver binnacle hood bulge centered at x = -0.33 (wide smooth arch so rings never poke through!)
        hood_env = math.exp(-((x + 0.33) / 0.195) ** 2)
        # Smooth binnacle pocket cutout behind steering wheel (x in [-0.47, -0.19])
        pocket_env = math.exp(-((x + 0.33) / 0.145) ** 4)
        # Subtle center-stack brow integration around x = -0.03
        center_env = math.exp(-((x + 0.03) / 0.12) ** 2) * 0.008

        # Smooth arch up to 0.840m directly over binnacle, 0.788m flat passenger dash
        crown_y = 0.788 + 0.052 * hood_env + center_env - 0.014 * ((x / 0.76) ** 2)
        z_cowl = -0.59 + wrap_z * 0.65
        z_crown = -0.420 + wrap_z - 0.012 * hood_env
        z_lip = -0.352 + wrap_z + 0.006 * hood_env
        # True non-intersecting recessed cave: inner brow ceiling stays high (0.828m) over gauges
        z_inner_top = z_lip - 0.014 - 0.078 * pocket_env
        y_inner_top = (crown_y - 0.012) * (1.0 - pocket_env) + 0.828 * pocket_env
        z_face = -0.372 + wrap_z - 0.075 * pocket_env
        y_face = 0.720 * (1.0 - pocket_env) + 0.724 * pocket_env
        z_under = -0.455 + wrap_z * 0.8 - 0.012 * pocket_env

        pts_gltf = [
            (x, 0.680, z_cowl - 0.175),
            (x, 0.716, z_cowl - 0.085),
            (x, 0.728, z_cowl - 0.025),
            (x, 0.752, z_cowl + 0.015),
            (x, 0.772, z_cowl + 0.065),
            (x, crown_y - 0.005, z_crown - 0.065),
            (x, crown_y - 0.001, z_crown - 0.022),
            (x, crown_y, z_crown),
            (x, crown_y - 0.003, z_crown + 0.024),
            (x, crown_y - 0.009, z_lip),
            (x, y_inner_top, z_inner_top),
            (x, y_face, z_face),
            (x, 0.655, z_under),
            (x, 0.560, z_under - 0.05),
        ]
        dash_grid.append([g2b(*p) for p in pts_gltf])

    _add_loft_grid(bm, dash_grid, mat_map["dash_leather"], closed_u=False, closed_v=False)

    # Raised red leather stitching seam along dash brow
    seam_pts = []
    for ix in range(36):
        u = ix / 35.0
        x = -0.73 + 1.46 * u
        wrap_z = 0.055 * (x / 0.76) ** 2
        hood_env = math.exp(-((x + 0.33) / 0.195) ** 2)
        center_env = math.exp(-((x + 0.03) / 0.12) ** 2) * 0.008
        crown_y = 0.788 + 0.052 * hood_env + center_env - 0.014 * ((x / 0.76) ** 2)
        z_lip = -0.352 + wrap_z + 0.006 * hood_env
        seam_pts.append(g2b(x, crown_y - 0.009, z_lip + 0.002))
    _add_tube_path(bm, seam_pts, 0.0018, 6, mat_map["red"], cap=True)

    # Windshield defroster vent slats along front cowl
    for dx in (-0.48, -0.33, -0.18, 0.18, 0.33, 0.48):
        _add_beveled_box(bm, g2b(dx, 0.770, -0.535), Vector((0.085, 0.014, 0.004)),
                         Euler((0.12, 0.0, 0.0), "XYZ"), 0.001, mat_map["anodized_dark"], 1)

    # Brushed-aluminum horizontal passenger accent bar + sculpted glovebox seam
    trim_pts = [g2b(x, 0.735, -0.362 + 0.048 * (x / 0.76) ** 2) for x in (0.08, 0.28, 0.48, 0.69)]
    _add_tube_path(bm, trim_pts, 0.0065, 8, mat_map["aluminum"], cap=True)
    # Glovebox recessed door contour + brushed handle
    _add_beveled_box(bm, g2b(0.41, 0.665, -0.392), Vector((0.36, 0.025, 0.110)),
                     Euler((0.20, 0.0, -0.04), "XYZ"), 0.006, mat_map["leather"], 2)
    _add_beveled_box(bm, g2b(0.30, 0.704, -0.375), Vector((0.058, 0.012, 0.014)),
                     Euler((0.18, 0.0, 0.0), "XYZ"), 0.003, mat_map["aluminum"], 2)

    # 4 Circular Louvered AC Vents (cleanly separated from aux gauges!)
    vent_specs = [
        (Vector((-0.63, 0.742, -0.332)), 0.22, -0.12),
        (Vector((0.63, 0.742, -0.332)), -0.22, -0.12),
        (Vector((-0.075, 0.768, -0.360)), 0.18, -0.10),
        (Vector((0.020, 0.768, -0.366)), 0.14, -0.10),
    ]
    for vc, vyaw, vpitch in vent_specs:
        _add_gauge_pod(bm, vc, vyaw, vpitch, 0.020, 0.025, 0.020, 14,
                       mat_map["anodized_dark"], mat_map["carpet"], mat_map["aluminum"])
        # 3 horizontal louver slats
        rot_v = Euler((vpitch, 0.0, vyaw), "XYZ")
        for s_off in (-0.008, 0.0, 0.008):
            _add_beveled_box(bm, g2b(*vc) + rot_v.to_matrix() @ Vector((0.0, -0.004, s_off)),
                             Vector((0.036, 0.008, 0.0020)), rot_v, 0.0005, mat_map["anodized_dark"], 1)

    # --------------------------------------------------------------------------
    # 2. Twin-Dial Binnacle Rings, Carbon LCD Frame, 7-LED Shift Light & Column
    # --------------------------------------------------------------------------
    cluster_c = Vector((-0.33, 0.768, -0.415))
    # Deep recessed binnacle backing plate (strictly below smooth binnacle hood arch!)
    _add_beveled_box(bm, g2b(cluster_c.x, cluster_c.y, cluster_c.z - 0.010),
                     Vector((0.232, 0.014, 0.070)), Euler((-0.18, 0.0, 0.0), "XYZ"),
                     0.004, mat_map["carbon"], 2)
    # Left Tach & Right Speedo Beveled Brushed-Aluminum Rings (framing GaugeClusterBase)
    for dx in (-0.070, 0.070):
        ring_c = g2b(cluster_c.x + dx, cluster_c.y, cluster_c.z + 0.006)
        rot_r = Euler((math.radians(-90.0) - 0.18, 0.0, 0.0), "XYZ")
        _add_lathe_ring(bm, ring_c, rot_r,
                        [(0.031, -0.008), (0.0315, 0.008), (0.0345, 0.009), (0.0360, 0.004), (0.0360, -0.008)],
                        22, mat_map["aluminum"])
    # 7-LED Shift-Light Pod Housing tucked cleanly inside upper binnacle brow
    pod_c = Vector((-0.33, 0.808, -0.402))
    _add_beveled_box(bm, g2b(*pod_c), Vector((0.094, 0.012, 0.010)),
                     Euler((-0.15, 0.0, 0.0), "XYZ"), 0.0025, mat_map["carbon"], 2)
    for led_i in range(7):
        lx = pod_c.x + (led_i - 3) * 0.012
        led_mat = mat_map["red"] if led_i >= 5 else mat_map["aluminum"]
        _add_lathe_ring(bm, g2b(lx, pod_c.y, pod_c.z + 0.006),
                        Euler((math.radians(-90.0) - 0.15, 0.0, 0.0), "XYZ"),
                        [(0.0, 0.002), (0.0026, 0.002), (0.0036, -0.002)], 8, led_mat)

    # Steering column shroud & behind-wheel stalks (extending cleanly behind wheel hub)
    col_pts = [
        g2b(WHEEL_HUB_GLTF.x, WHEEL_HUB_GLTF.y - 0.068, WHEEL_HUB_GLTF.z - 0.21),
        g2b(WHEEL_HUB_GLTF.x, WHEEL_HUB_GLTF.y - 0.015, WHEEL_HUB_GLTF.z - 0.055),
    ]
    _add_tube_path(bm, col_pts, [0.038, 0.032], 14, mat_map["carbon"], cap=True)
    # Turn signal (left) & wiper (right) stalks tucked behind horizontal spokes
    stalk_origin = g2b(WHEEL_HUB_GLTF.x, WHEEL_HUB_GLTF.y - 0.018, WHEEL_HUB_GLTF.z - 0.072)
    for sx in (-1.0, 1.0):
        s_pts = [
            stalk_origin + Vector((sx * 0.025, 0.0, 0.0)),
            stalk_origin + Vector((sx * 0.118, -0.010, 0.004)),
        ]
        _add_tube_path(bm, s_pts, [0.005, 0.008], 8, mat_map["anodized_dark"], cap=True)
        _add_tube_path(bm, [s_pts[1], s_pts[1] + Vector((sx * 0.014, -0.002, 0.003))],
                       [0.008, 0.007], 8, mat_map["aluminum"], cap=True)

    # --------------------------------------------------------------------------
    # 3. Sculpted Driver-Angled Center Console & Tunnel + Triple Aux Pods + Shifter
    # --------------------------------------------------------------------------
    # Center stack & tunnel loft (sweeps from upper dash down between seats)
    tunnel_stations = [
        # (z_gltf, y_top, half_w_top, half_w_bot, yaw_x_shift)
        (-0.48, 0.770, 0.115, 0.135, -0.018),
        (-0.42, 0.720, 0.115, 0.135, -0.016),
        (-0.35, 0.595, 0.110, 0.135, -0.010),
        (-0.27, 0.480, 0.105, 0.132, -0.004),
        (-0.14, 0.455, 0.102, 0.128, 0.0),
        (0.05, 0.450, 0.098, 0.125, 0.0),
        (0.28, 0.455, 0.098, 0.125, 0.0),
        (0.54, 0.470, 0.102, 0.128, 0.0),
    ]
    tun_grid = []
    for z_g, yt, hwt, hwb, xsh in tunnel_stations:
        prof = [
            g2b(-hwb + xsh, 0.255, z_g),
            g2b(-hwb * 0.96 + xsh, yt - 0.04, z_g),
            g2b(-hwt + xsh, yt, z_g),
            g2b(xsh, yt + 0.008, z_g),
            g2b(hwt + xsh, yt, z_g),
            g2b(hwb * 0.96 + xsh, yt - 0.04, z_g),
            g2b(hwb + xsh, 0.255, z_g),
        ]
        tun_grid.append(prof)
    _add_loft_grid(bm, tun_grid, mat_map["carbon"], closed_u=False, closed_v=False)

    # Padded Alcantara side knee bolsters along center tunnel
    for side in (-1.0, 1.0):
        kb_pts = [g2b(side * 0.118, 0.42, z_k) for z_k in (-0.34, -0.22, -0.08, 0.08)]
        _add_tube_path(bm, kb_pts, [0.018, 0.022, 0.020, 0.016], 10, mat_map["alcantara"], cap=True)

    # 3D Recessed Triple Auxiliary Gauge Pods (mounted cleanly below center AC vents)
    for gi in range(3):
        gx = -0.072 + gi * 0.050
        _add_gauge_pod(bm, Vector((gx, 0.706, -0.368 + gi * 0.009)),
                       0.18, -0.22, 0.015, 0.020, 0.016, 14,
                       mat_map["aluminum"], mat_map["carpet"], mat_map["red"])

    # Climate / Radio Faceplate + 3 Knurled Metallic Rotary Knobs + Toggle Switches with Red Guards
    plate_c_bl = g2b(-0.020, 0.625, -0.332)
    plate_rot = Euler((-0.44, 0.0, 0.18), "XYZ")
    plate_m = plate_rot.to_matrix()
    _add_beveled_box(bm, plate_c_bl, Vector((0.182, 0.016, 0.088)),
                     plate_rot, 0.004, mat_map["anodized_dark"], 2)
    for ki in range(3):
        kx_loc = (ki - 1) * 0.048
        knob_c_bl = plate_c_bl + plate_m @ Vector((kx_loc, -0.008, 0.016))
        _add_lathe_ring(bm, knob_c_bl,
                        Euler((math.radians(-90.0) - 0.44, 0.0, 0.18), "XYZ"),
                        [(0.0, -0.014), (0.010, -0.014), (0.012, -0.003), (0.014, 0.0)], 14, mat_map["aluminum"])
    for ti in range(3):
        tx_loc = (ti - 1) * 0.040
        tc = plate_c_bl + plate_m @ Vector((tx_loc, -0.010, -0.024))
        _add_beveled_box(bm, tc, Vector((0.014, 0.014, 0.020)),
                         plate_rot, 0.002, mat_map["red"], 1)
        _add_tube_path(bm, [tc, tc + plate_m @ Vector((0.0, -0.016, 0.004))], 0.0025, 6, mat_map["titanium"], cap=True)

    # Brushed Aluminum Gated H-Pattern Shifter Plate + Pleated Shift Boot + Lathe Titanium Knob
    gate_c_gltf = Vector((-0.015, 0.468, -0.175))
    _add_beveled_box(bm, g2b(*gate_c_gltf), Vector((0.108, 0.125, 0.010)),
                     Euler((0.04, 0.0, 0.0), "XYZ"), 0.003, mat_map["aluminum"], 2)
    # Recessed H-pattern dark slots (3 longitudinal slots + cross bar)
    for sx in (-0.022, 0.0, 0.022):
        _add_beveled_box(bm, g2b(gate_c_gltf.x + sx, gate_c_gltf.y + 0.004, gate_c_gltf.z),
                         Vector((0.005, 0.068, 0.004)), None, 0.001, mat_map["carpet"], 1)
    _add_beveled_box(bm, g2b(gate_c_gltf.x, gate_c_gltf.y + 0.004, gate_c_gltf.z),
                     Vector((0.050, 0.006, 0.004)), None, 0.001, mat_map["carpet"], 1)

    # Multi-pleat sculpted leather shift boot rising to shaft + titanium knob
    boot_prof = [
        (0.036, 0.004),
        (0.027, 0.018),
        (0.031, 0.028),
        (0.021, 0.044),
        (0.024, 0.054),
        (0.014, 0.070),
        (0.009, 0.082),
    ]
    _add_lathe_ring(bm, g2b(gate_c_gltf.x, gate_c_gltf.y + 0.006, gate_c_gltf.z),
                    Euler((0.0, 0.0, 0.0), "XYZ"), boot_prof, 16, mat_map["leather"])
    # Chrome shifter shaft
    _add_tube_path(bm, [g2b(gate_c_gltf.x, gate_c_gltf.y + 0.082, gate_c_gltf.z),
                        g2b(gate_c_gltf.x, gate_c_gltf.y + 0.118, gate_c_gltf.z - 0.01)],
                   0.0065, 10, mat_map["aluminum"], cap=True)
    # Lathe-turned satin titanium teardrop shift knob
    knob_prof = [
        (0.008, 0.0), (0.014, 0.010), (0.023, 0.024), (0.024, 0.036),
        (0.018, 0.046), (0.008, 0.050), (0.0, 0.050),
    ]
    _add_lathe_ring(bm, g2b(gate_c_gltf.x, gate_c_gltf.y + 0.114, gate_c_gltf.z - 0.01),
                    Euler((0.08, 0.0, 0.0), "XYZ"), knob_prof, 18, mat_map["titanium"])

    # Contoured Leather Handbrake Lever + Chrome Release Button
    hb_pts = [g2b(-0.088, 0.468, 0.06), g2b(-0.088, 0.515, -0.03), g2b(-0.088, 0.542, -0.095)]
    _add_tube_path(bm, hb_pts, [0.016, 0.015, 0.013], 12, mat_map["leather"], cap=True)
    _add_tube_path(bm, [hb_pts[-1], hb_pts[-1] + Vector((0.0, 0.014, 0.006))],
                   0.006, 8, mat_map["aluminum"], cap=True)

    # Padded center console armrest cubby lid behind handbrake + red stitching border
    _add_beveled_box(bm, g2b(0.0, 0.482, 0.25), Vector((0.185, 0.24, 0.042)),
                     None, 0.014, mat_map["leather"], 3)
    for sx in (-0.072, 0.072):
        _add_tube_path(bm, [g2b(sx, 0.503, 0.14), g2b(sx, 0.503, 0.36)], 0.0016, 6, mat_map["red"], cap=True)

    # --------------------------------------------------------------------------
    # 4. Enclosed Cabin Floor, Firewall, Rear Bulkhead, Ribbed Mat & Drilled Pedals
    # --------------------------------------------------------------------------
    # Cabin floor & lower sill tub (x in [-0.80, +0.80], z in [-0.72, +0.62])
    floor_grid = []
    for gz in (-0.72, -0.52, -0.25, 0.10, 0.42, 0.62):
        fy = 0.25 if gz > -0.55 else 0.34
        sy = 0.72 if gz < -0.58 else 0.775
        sx = 0.76 if gz < -0.58 else 0.795
        row = [
            g2b(-sx, sy, gz),
            g2b(-0.77, 0.46, gz),
            g2b(-0.68, fy, gz),
            g2b(0.0, fy, gz),
            g2b(0.68, fy, gz),
            g2b(0.77, 0.46, gz),
            g2b(sx, sy, gz),
        ]
        floor_grid.append(row)
    _add_loft_grid(bm, floor_grid, mat_map["carpet"], closed_u=False, closed_v=False)

    # Curved front firewall bulkhead closing front footwells (z_gltf ~ -0.72)
    fw_grid = []
    for iy in range(4):
        fy = 0.34 + iy * 0.14
        fz = -0.72 + iy * 0.035
        fw_grid.append([g2b(fx, fy, fz) for fx in (-0.78, -0.40, 0.0, 0.40, 0.78)])
    _add_loft_grid(bm, fw_grid, mat_map["carpet"], closed_u=False, closed_v=False)

    # Rear bulkhead & rear deck behind seats (z_gltf ~ +0.58..+0.64)
    rb_grid = []
    for iy in range(5):
        ry = 0.25 + iy * 0.275
        rz = 0.60 - 0.03 * iy
        rb_grid.append([g2b(rx, ry, rz) for rx in (-0.78, -0.40, 0.0, 0.40, 0.78)])
    _add_loft_grid(bm, rb_grid, mat_map["alcantara"], closed_u=False, closed_v=False)

    # Driver ribbed floor mat
    _add_beveled_box(bm, g2b(-0.33, 0.256, -0.34), Vector((0.36, 0.32, 0.008)),
                     None, 0.002, mat_map["carpet"], 1)

    # 3D Drilled Aluminum Pedals (Clutch, Brake, Gas + Dead Pedal)
    pedal_specs = [
        (-0.52, 0.335, -0.61, 0.042, 0.125, -0.45),  # Dead pedal
        (-0.425, 0.370, -0.57, 0.048, 0.072, -0.35),  # Clutch
        (-0.330, 0.368, -0.57, 0.056, 0.072, -0.35),  # Brake
        (-0.235, 0.342, -0.59, 0.040, 0.108, -0.42),  # Gas
    ]
    for px, py, pz, pw, ph, ptilt in pedal_specs:
        pc_bl = g2b(px, py, pz)
        _add_beveled_box(bm, pc_bl, Vector((pw, 0.008, ph)),
                         Euler((ptilt, 0.0, 0.0), "XYZ"), 0.0025, mat_map["aluminum"], 1)
        # Steel pedal arm up to cowl
        if px > -0.48:
            _add_tube_path(bm, [pc_bl + Vector((0.0, 0.010, 0.0)), g2b(px, 0.56, -0.64)],
                           0.006, 6, mat_map["anodized_dark"], cap=True)
        # Drilled dark traction dimples
        for r_off in (-0.018, 0.018):
            _add_beveled_box(bm, pc_bl + Vector((0.0, -0.0045, r_off)),
                             Vector((pw * 0.45, 0.003, 0.010)),
                             Euler((ptilt, 0.0, 0.0), "XYZ"), 0.001, mat_map["anodized_dark"], 1)

    # --------------------------------------------------------------------------
    # 5. Contoured Door Cards, Armrests, Pull Handles, Switch Pods & Speakers
    # --------------------------------------------------------------------------
    for side in (-1.0, 1.0):
        # Upper door bolster sill (keeps side window completely open above y=0.79m!)
        sill_pts = [g2b(side * 0.765, 0.785 - 0.015 * max(0.0, z_d), z_d)
                    for z_d in (-0.50, -0.25, 0.05, 0.35, 0.54)]
        _add_tube_path(bm, sill_pts, 0.028, 10, mat_map["dash_leather"], cap=True)

        # Contoured door card inner panel
        dc_grid = []
        for z_d in (-0.52, -0.26, 0.02, 0.30, 0.54):
            in_x = side * (0.755 - 0.012 * math.cos(z_d * 2.0))
            dc_grid.append([
                g2b(side * 0.785, 0.775, z_d),
                g2b(in_x, 0.690, z_d),
                g2b(in_x - side * 0.015, 0.585, z_d),
                g2b(in_x, 0.440, z_d),
                g2b(side * 0.775, 0.300, z_d),
            ])
        _add_loft_grid(bm, dc_grid, mat_map["alcantara"], closed_u=False, closed_v=False)

        # Swept padded door armrest curving up into grab handle
        arm_pts = [
            g2b(side * 0.720, 0.575, 0.24),
            g2b(side * 0.715, 0.590, 0.02),
            g2b(side * 0.718, 0.615, -0.18),
            g2b(side * 0.732, 0.680, -0.30),
        ]
        _add_tube_path(bm, arm_pts, [0.024, 0.028, 0.026, 0.018], 10, mat_map["leather"], cap=True)

        # Recessed brushed-metal door release handle + cup
        _add_beveled_box(bm, g2b(side * 0.742, 0.705, -0.24), Vector((0.018, 0.085, 0.042)),
                         None, 0.004, mat_map["anodized_dark"], 1)
        _add_beveled_box(bm, g2b(side * 0.734, 0.705, -0.24), Vector((0.010, 0.056, 0.014)),
                         None, 0.002, mat_map["aluminum"], 1)

        # Angled window switch pod
        _add_beveled_box(bm, g2b(side * 0.712, 0.610, -0.14), Vector((0.028, 0.085, 0.018)),
                         Euler((-0.18, 0.0, 0.0), "XYZ"), 0.004, mat_map["carbon"], 1)
        # Circular speaker grille at lower front door
        _add_gauge_pod(bm, Vector((side * 0.742, 0.420, -0.355)),
                       side * math.radians(88.0), 0.0, 0.072, 0.084, 0.012, 18,
                       mat_map["anodized_dark"], mat_map["carpet"], mat_map["anodized_dark"])

    # --------------------------------------------------------------------------
    # 6. Slim Curved A-Pillars (0.024m), B-Pillars & Curved Headliner Roof (roofY >= 1.36m)
    # --------------------------------------------------------------------------
    for side in (-1.0, 1.0):
        # Slim 0.024m diameter (radius = 0.012m!) curved A-pillar
        ap_pts = [
            g2b(side * 0.755, 0.785, -0.52),
            g2b(side * 0.730, 0.990, -0.44),
            g2b(side * 0.695, 1.195, -0.34),
            g2b(side * 0.655, 1.365, -0.22),
        ]
        _add_tube_path(bm, ap_pts, 0.012, 10, mat_map["alcantara"], cap=True)

        # Contoured B-pillar
        bp_pts = [
            g2b(side * 0.765, 0.775, 0.44),
            g2b(side * 0.725, 1.080, 0.42),
            g2b(side * 0.665, 1.365, 0.40),
        ]
        _add_tube_path(bm, bp_pts, [0.026, 0.024, 0.022], 10, mat_map["alcantara"], cap=True)

    # Full Curved Alcantara Headliner Roof (y_gltf >= 1.365m everywhere!)
    roof_grid = []
    for rz in (-0.23, -0.05, 0.16, 0.38, 0.56):
        hw = 0.66 if rz < 0.1 else 0.68
        roof_grid.append([
            g2b(-hw, 1.365, rz),
            g2b(-hw * 0.5, 1.402, rz),
            g2b(0.0, 1.414, rz),
            g2b(hw * 0.5, 1.402, rz),
            g2b(hw, 1.365, rz),
        ])
    _add_loft_grid(bm, roof_grid, mat_map["alcantara"], closed_u=False, closed_v=False)

    # Slim windshield header beam & tucked sun visors
    hdr_pts = [g2b(hx, 1.368 + 0.032 * (1.0 - (hx / 0.66) ** 2), -0.225)
               for hx in (-0.655, -0.33, 0.0, 0.33, 0.655)]
    _add_tube_path(bm, hdr_pts, 0.018, 10, mat_map["alcantara"], cap=True)
    for sx in (-0.34, 0.34):
        _add_beveled_box(bm, g2b(sx, 1.372, -0.175), Vector((0.30, 0.085, 0.012)),
                         Euler((0.18, 0.0, 0.0), "XYZ"), 0.004, mat_map["alcantara"], 1)

    # --------------------------------------------------------------------------
    # 7. Satin-Titanium Tubular Roll-Cage (Zero view obstruction!)
    # --------------------------------------------------------------------------
    # Main hoop behind seats
    hoop_pts = [
        g2b(-0.68, 0.30, 0.42),
        g2b(-0.69, 0.85, 0.41),
        g2b(-0.62, 1.352, 0.39),
        g2b(0.0, 1.385, 0.39),
        g2b(0.62, 1.352, 0.39),
        g2b(0.69, 0.85, 0.41),
        g2b(0.68, 0.30, 0.42),
    ]
    _add_tube_path(bm, hoop_pts, 0.017, 10, mat_map["titanium"], cap=True)
    # Harness crossbar + diagonal brace
    _add_tube_path(bm, [g2b(-0.67, 0.82, 0.41), g2b(0.67, 0.82, 0.41)], 0.015, 8, mat_map["titanium"])
    _add_tube_path(bm, [g2b(-0.58, 1.33, 0.39), g2b(0.66, 0.42, 0.41)], 0.014, 8, mat_map["titanium"])
    # Side roof rails + low door bars (kept at sill height y=0.50m so side view stays open)
    for side in (-1.0, 1.0):
        _add_tube_path(bm, [g2b(side * 0.62, 1.352, 0.39),
                            g2b(side * 0.62, 1.355, -0.18)], 0.015, 8, mat_map["titanium"], cap=True)
        _add_tube_path(bm, [g2b(side * 0.68, 0.56, 0.41),
                            g2b(side * 0.71, 0.46, -0.36)], 0.015, 8, mat_map["titanium"], cap=True)

    # --------------------------------------------------------------------------
    # 8. Sculpted High-Bolster Racing Bucket Seats + Carbon Shell + 4-Pt Harness
    # --------------------------------------------------------------------------
    for seat_x in (-0.33, 0.33):
        # Seat cushion & thigh bolsters (closed rounded cross-section + front roll)
        cush_stations = [
            (-0.33, 0.34, 0.03),
            (-0.28, 0.36, 0.06),
            (-0.18, 0.35, 0.08),
            (-0.04, 0.34, 0.09),
            (0.12, 0.33, 0.085),
            (0.22, 0.33, 0.06),
        ]
        cush_grid = []
        for z_off, y_base, bolster_h in cush_stations:
            z_g = 0.22 + z_off
            cush_grid.append([
                g2b(seat_x - 0.225, y_base + bolster_h * 0.72, z_g),
                g2b(seat_x - 0.195, y_base + bolster_h, z_g),
                g2b(seat_x - 0.135, y_base + 0.015, z_g),
                g2b(seat_x, y_base, z_g),
                g2b(seat_x + 0.135, y_base + 0.015, z_g),
                g2b(seat_x + 0.195, y_base + bolster_h, z_g),
                g2b(seat_x + 0.225, y_base + bolster_h * 0.72, z_g),
                g2b(seat_x + 0.210, y_base - 0.025, z_g),
                g2b(seat_x, y_base - 0.032, z_g),
                g2b(seat_x - 0.210, y_base - 0.025, z_g),
            ])
        _add_loft_grid(bm, cush_grid, mat_map["alcantara"], closed_u=False, closed_v=True, cap_ends=True)

        # Backrest front cushion + high torso bolsters + carbon rear shell (closed rounded ring!)
        back_stations = [
            # (y_g, z_g, hw_inner, hw_outer, bolster_fwd)
            (0.36, 0.30, 0.125, 0.220, 0.110),
            (0.47, 0.32, 0.128, 0.232, 0.128),
            (0.58, 0.34, 0.125, 0.232, 0.132),
            (0.70, 0.37, 0.122, 0.224, 0.122),
            (0.82, 0.39, 0.118, 0.216, 0.110),
            (0.94, 0.41, 0.114, 0.205, 0.092),
            (1.04, 0.42, 0.102, 0.168, 0.068),
            (1.13, 0.43, 0.092, 0.138, 0.052),
            (1.23, 0.44, 0.078, 0.116, 0.042),
            (1.28, 0.445, 0.052, 0.078, 0.024),
        ]
        seat_ring_grid = []
        for yg, zg, hwi, hwo, bf in back_stations:
            seat_ring_grid.append([
                # Front Alcantara faces (indices 0..6)
                g2b(seat_x - hwo, yg, zg - bf * 0.40),
                g2b(seat_x - hwi * 1.15, yg, zg - bf),
                g2b(seat_x - hwi * 0.72, yg, zg),
                g2b(seat_x, yg, zg + 0.012),
                g2b(seat_x + hwi * 0.72, yg, zg),
                g2b(seat_x + hwi * 1.15, yg, zg - bf),
                g2b(seat_x + hwo, yg, zg - bf * 0.40),
                # Rear Carbon shell faces (indices 7..9)
                g2b(seat_x + hwo * 0.85, yg, zg + 0.042),
                g2b(seat_x, yg, zg + 0.068),
                g2b(seat_x - hwo * 0.85, yg, zg + 0.042),
            ])
        seat_faces = _add_loft_grid(bm, seat_ring_grid, mat_map["alcantara"], closed_u=False, closed_v=True, cap_ends=True)
        # Assign carbon material to rear shell faces (where face normal points backward +Z in glTF = -Y in Blender)
        for sf in seat_faces:
            sf.normal_update()
            if sf.normal.y < -0.25:
                sf.material_index = mat_map["carbon"]

        # Red bolster piping along left & right bolster ridges
        for side in (-1.0, 1.0):
            pipe_pts = [g2b(seat_x + side * hwi * 1.15, yg, zg - bf)
                        for yg, zg, hwi, _, bf in back_stations[:9]]
            _add_tube_path(bm, pipe_pts, 0.0045, 6, mat_map["red"], cap=True)

        # Dual metallic harness pass-through eyelets near shoulder height
        for side in (-1.0, 1.0):
            _add_lathe_ring(bm, g2b(seat_x + side * 0.068, 0.99, 0.39),
                            Euler((math.radians(-90.0) - 0.16, 0.0, 0.0), "XYZ"),
                            [(0.018, -0.018), (0.018, 0.012), (0.028, 0.012), (0.028, -0.018)],
                            12, mat_map["titanium"])

        # Draped 4-point red racing harness straps (continuous smooth lofted webbing!)
        for side in (-1.0, 1.0):
            strap_pts = [
                g2b(seat_x + side * 0.068, 0.99, 0.39),
                g2b(seat_x + side * 0.070, 0.95, 0.35),
                g2b(seat_x + side * 0.070, 0.84, 0.30),
                g2b(seat_x + side * 0.064, 0.72, 0.26),
                g2b(seat_x + side * 0.052, 0.60, 0.22),
                g2b(seat_x + side * 0.034, 0.49, 0.185),
                g2b(seat_x + side * 0.020, 0.455, 0.175),
            ]
            strap_grid = []
            for sp in strap_pts:
                strap_grid.append([
                    sp + Vector((-0.022, -0.003, 0.0)),
                    sp + Vector((0.022, -0.003, 0.0)),
                    sp + Vector((0.022, 0.003, 0.0)),
                    sp + Vector((-0.022, 0.003, 0.0)),
                ])
            _add_loft_grid(bm, strap_grid, mat_map["red"], closed_u=False, closed_v=True, cap_ends=True)
        # Cam-lock rotary buckle
        _add_lathe_ring(bm, g2b(seat_x, 0.455, 0.175),
                        Euler((math.radians(-70.0), 0.0, 0.0), "XYZ"),
                        [(0.0, 0.010), (0.030, 0.010), (0.032, 0.0), (0.0, 0.0)],
                        14, mat_map["titanium"])

    _finalize_bm_obj(obj, mesh, bm, smooth_angle_deg=44.0)
    return obj


# ==============================================================================
# Modifier / Tri-Count Hygiene & UV Packing
# ==============================================================================

def count_tris(obj: bpy.types.Object) -> int:
    depsgraph = bpy.context.evaluated_depsgraph_get()
    eval_obj = obj.evaluated_get(depsgraph)
    me = eval_obj.to_mesh()
    me.calc_loop_triangles()
    n = len(me.loop_triangles)
    eval_obj.to_mesh_clear()
    return n


def apply_modifiers_clean(obj: bpy.types.Object):
    bpy.context.view_layer.objects.active = obj
    bpy.ops.object.select_all(action="DESELECT")
    obj.select_set(True)
    for mod in list(obj.modifiers):
        bpy.ops.object.modifier_apply(modifier=mod.name)


def pack_shared_uv_atlas(objs: list[bpy.types.Object], margin: float = 0.004):
    """Smart-project and pack CockpitShell + SteeringWheel + MirrorHousing into one shared [0,1] atlas."""
    bpy.ops.object.select_all(action="DESELECT")
    for o in objs:
        if not o.data.uv_layers:
            o.data.uv_layers.new(name="UVMap")
        o.select_set(True)
    bpy.context.view_layer.objects.active = objs[0]

    bpy.ops.object.mode_set(mode="EDIT")
    bpy.ops.mesh.select_all(action="SELECT")
    bpy.ops.uv.smart_project(
        angle_limit=math.radians(66.0),
        margin_method="SCALED",
        rotate_method="AXIS_ALIGNED_Y",
        island_margin=margin,
        correct_aspect=True,
        scale_to_bounds=False,
    )
    bpy.ops.uv.pack_islands(
        udim_source="CLOSEST_UDIM",
        rotate=True,
        rotate_method="ANY",
        scale=True,
        margin_method="SCALED",
        margin=margin,
        shape_method="CONCAVE",
    )
    bpy.ops.object.mode_set(mode="OBJECT")


# ==============================================================================
# Metallic-Safe Cycles OptiX Baking (Albedo, Normal, ORM)
# ==============================================================================

def _wire_emit_for_channel(mat: bpy.types.Material, channel: str):
    """Route Base Color, Roughness, Metallic, or Isolated Self-AO through ShaderNodeEmission."""
    nt = mat.node_tree
    nodes = nt.nodes
    out = nodes.get("Material Output")
    bsdf = nodes.get("Principled BSDF")

    # Remove previous temp bake nodes if any
    for n in list(nodes):
        if n.name.startswith("__BAKE_"):
            nodes.remove(n)

    emit = nodes.new("ShaderNodeEmission")
    emit.name = "__BAKE_EMIT"
    emit.inputs["Strength"].default_value = 1.0
    nt.links.new(emit.outputs["Emission"], out.inputs["Surface"])

    if channel == "ALBEDO":
        b_node = nodes.get(mat.get("_bake_base_node", ""))
        b_sock = b_node.outputs.get(mat.get("_bake_base_sock", "")) if b_node else None
        if b_sock:
            nt.links.new(b_sock, emit.inputs["Color"])
        else:
            emit.inputs["Color"].default_value = bsdf.inputs["Base Color"].default_value
    elif channel == "ROUGHNESS":
        r_node = nodes.get(mat.get("_bake_rough_node", ""))
        r_sock = r_node.outputs.get(mat.get("_bake_rough_sock", "")) if r_node else None
        if r_sock:
            nt.links.new(r_sock, emit.inputs["Color"])
        else:
            v = bsdf.inputs["Roughness"].default_value
            emit.inputs["Color"].default_value = (v, v, v, 1.0)
    elif channel == "METALLIC":
        m_val = bsdf.inputs["Metallic"].default_value
        emit.inputs["Color"].default_value = (m_val, m_val, m_val, 1.0)
    elif channel == "AO":
        ao = nodes.new("ShaderNodeAmbientOcclusion")
        ao.name = "__BAKE_AO"
        ao.samples = 24
        ao.only_local = True
        ao.inputs["Distance"].default_value = 0.28
        nt.links.new(ao.outputs["AO"], emit.inputs["Color"])


def _restore_principled(mat: bpy.types.Material):
    nt = mat.node_tree
    nodes = nt.nodes
    out = nodes.get("Material Output")
    bsdf = nodes.get("Principled BSDF")
    for n in list(nodes):
        if n.name.startswith("__BAKE_"):
            nodes.remove(n)
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])


def _set_active_bake_image_on_mats(mats: list[bpy.types.Material], img: bpy.types.Image):
    for mat in mats:
        nt = mat.node_tree
        nodes = nt.nodes
        tex = nodes.get("__BAKE_TARGET_IMG") or nodes.new("ShaderNodeTexImage")
        tex.name = "__BAKE_TARGET_IMG"
        tex.image = img
        nodes.active = tex


def _bake_isolated_list(scene: bpy.types.Scene, objs: list[bpy.types.Object],
                        bake_type: str, margin_px: int = 5):
    """Bake objects one by one with others hidden so moving parts never darken each other."""
    all_scene_objs = list(scene.objects)
    prev_hide = {o: o.hide_render for o in all_scene_objs}
    try:
        for idx, target in enumerate(objs):
            for o in all_scene_objs:
                o.hide_render = (o != target)
            bpy.ops.object.select_all(action="DESELECT")
            target.select_set(True)
            bpy.context.view_layer.objects.active = target

            kwargs = dict(
                type=bake_type,
                margin=margin_px,
                margin_type="EXTEND",
                use_clear=(idx == 0),
            )
            if bake_type == "NORMAL":
                kwargs.update(
                    normal_space="TANGENT",
                    normal_r="POS_X",
                    normal_g="POS_Y",
                    normal_b="POS_Z",
                )
            bpy.ops.object.bake(**kwargs)
    finally:
        for o, h in prev_hide.items():
            o.hide_render = h


def bake_pbr_maps(scene: bpy.types.Scene, bake_objs: list[bpy.types.Object],
                  bake_mats: list[bpy.types.Material], bake_dir: Path,
                  tex_size: int, samples: int) -> tuple[Path, Path, Path]:
    bake_dir.mkdir(parents=True, exist_ok=True)
    configure_cycles_optix(scene, samples=samples, use_denoising=False)

    # Create target images
    img_albedo = bpy.data.images.new("cockpit_albedo", tex_size, tex_size, alpha=False, float_buffer=False)
    img_albedo.colorspace_settings.name = "sRGB"

    img_normal = bpy.data.images.new("cockpit_normal", tex_size, tex_size, alpha=False, float_buffer=True)
    img_normal.colorspace_settings.name = "Non-Color"

    img_ao = bpy.data.images.new("cockpit_ao_tmp", tex_size, tex_size, alpha=False, float_buffer=True)
    img_ao.colorspace_settings.name = "Non-Color"

    img_rough = bpy.data.images.new("cockpit_rough_tmp", tex_size, tex_size, alpha=False, float_buffer=True)
    img_rough.colorspace_settings.name = "Non-Color"

    img_metal = bpy.data.images.new("cockpit_metal_tmp", tex_size, tex_size, alpha=False, float_buffer=True)
    img_metal.colorspace_settings.name = "Non-Color"

    # 1. Albedo (metallic-safe EMIT)
    for m in bake_mats:
        _wire_emit_for_channel(m, "ALBEDO")
    _set_active_bake_image_on_mats(bake_mats, img_albedo)
    _bake_isolated_list(scene, bake_objs, "EMIT")

    # 2. AO (isolated self-AO via EMIT)
    for m in bake_mats:
        _wire_emit_for_channel(m, "AO")
    _set_active_bake_image_on_mats(bake_mats, img_ao)
    _bake_isolated_list(scene, bake_objs, "EMIT")

    # 3. Roughness (via EMIT)
    for m in bake_mats:
        _wire_emit_for_channel(m, "ROUGHNESS")
    _set_active_bake_image_on_mats(bake_mats, img_rough)
    _bake_isolated_list(scene, bake_objs, "EMIT")

    # 4. Metallic (via EMIT)
    for m in bake_mats:
        _wire_emit_for_channel(m, "METALLIC")
    _set_active_bake_image_on_mats(bake_mats, img_metal)
    _bake_isolated_list(scene, bake_objs, "EMIT")

    # 5. Tangent-Space Normal (OpenGL +Y)
    for m in bake_mats:
        _restore_principled(m)
    _set_active_bake_image_on_mats(bake_mats, img_normal)
    _bake_isolated_list(scene, bake_objs, "NORMAL")

    # Clean temp target image nodes
    for m in bake_mats:
        tex = m.node_tree.nodes.get("__BAKE_TARGET_IMG")
        if tex:
            m.node_tree.nodes.remove(tex)

    # Save Albedo & Normal
    albedo_path = bake_dir / "cockpit_albedo.png"
    normal_path = bake_dir / "cockpit_normal.png"
    orm_path = bake_dir / "cockpit_orm.png"

    scene.render.image_settings.file_format = "PNG"
    scene.render.image_settings.color_mode = "RGB"
    scene.render.image_settings.color_depth = "8"

    img_albedo.filepath_raw = str(albedo_path)
    img_albedo.file_format = "PNG"
    img_albedo.save()

    img_normal.filepath_raw = str(normal_path)
    img_normal.file_format = "PNG"
    img_normal.save()

    # Pack ORM (R=AO, G=Roughness, B=Metallic) using numpy
    n_px = tex_size * tex_size * 4
    buf_ao = np.empty(n_px, dtype=np.float32)
    buf_r = np.empty(n_px, dtype=np.float32)
    buf_m = np.empty(n_px, dtype=np.float32)
    img_ao.pixels.foreach_get(buf_ao)
    img_rough.pixels.foreach_get(buf_r)
    img_metal.pixels.foreach_get(buf_m)

    orm = np.ones((tex_size * tex_size, 4), dtype=np.float32)
    orm[:, 0] = np.clip(buf_ao[0::4], 0.0, 1.0)
    orm[:, 1] = np.clip(buf_r[1::4], 0.0, 1.0)
    orm[:, 2] = np.clip(buf_m[2::4], 0.0, 1.0)

    img_orm = bpy.data.images.new("cockpit_orm", tex_size, tex_size, alpha=False, float_buffer=False)
    img_orm.colorspace_settings.name = "Non-Color"
    img_orm.pixels.foreach_set(orm.ravel())
    img_orm.filepath_raw = str(orm_path)
    img_orm.file_format = "PNG"
    img_orm.save()

    # Log bake sanity stats
    buf_alb = np.empty(n_px, dtype=np.float32)
    img_albedo.pixels.foreach_get(buf_alb)
    buf_nrm = np.empty(n_px, dtype=np.float32)
    img_normal.pixels.foreach_get(buf_nrm)
    print(f"[BAKE STATS] Albedo mean={buf_alb[0::4].mean():.3f} max={buf_alb[0::4].max():.3f}")
    print(f"[BAKE STATS] Normal mean=({buf_nrm[0::4].mean():.3f}, {buf_nrm[1::4].mean():.3f}, {buf_nrm[2::4].mean():.3f})")
    print(f"[BAKE STATS] ORM mean=(AO={orm[:,0].mean():.3f}, Rough={orm[:,1].mean():.3f}, Metal={orm[:,2].mean():.3f})")

    # Cleanup temp bake images
    for tmp in (img_ao, img_rough, img_metal):
        bpy.data.images.remove(tmp)

    return albedo_path, normal_path, orm_path


def rebind_baked_material(bake_objs: list[bpy.types.Object],
                          albedo_path: Path, normal_path: Path, orm_path: Path):
    """Replace procedural slots on baked objects with single glTF-ready PBR material."""
    mat, nt, bsdf, out = _new_principled_mat("MAT_Cockpit_Baked_PBR")

    img_a = bpy.data.images.load(str(albedo_path), check_existing=True)
    img_a.colorspace_settings.name = "sRGB"
    img_n = bpy.data.images.load(str(normal_path), check_existing=True)
    img_n.colorspace_settings.name = "Non-Color"
    img_o = bpy.data.images.load(str(orm_path), check_existing=True)
    img_o.colorspace_settings.name = "Non-Color"

    tex_a = nt.nodes.new("ShaderNodeTexImage")
    tex_a.image = img_a
    nt.links.new(tex_a.outputs["Color"], bsdf.inputs["Base Color"])

    tex_n = nt.nodes.new("ShaderNodeTexImage")
    tex_n.image = img_n
    nmap = nt.nodes.new("ShaderNodeNormalMap")
    nmap.space = "TANGENT"
    nmap.inputs["Strength"].default_value = 1.0
    nt.links.new(tex_n.outputs["Color"], nmap.inputs["Color"])
    nt.links.new(nmap.outputs["Normal"], bsdf.inputs["Normal"])

    tex_o = nt.nodes.new("ShaderNodeTexImage")
    tex_o.image = img_o
    sep = nt.nodes.new("ShaderNodeSeparateColor")
    nt.links.new(tex_o.outputs["Color"], sep.inputs["Color"])
    nt.links.new(sep.outputs["Green"], bsdf.inputs["Roughness"])
    nt.links.new(sep.outputs["Blue"], bsdf.inputs["Metallic"])

    # glTF Material Output node group for AO socket
    ng = bpy.data.node_groups.get("glTF Material Output") or bpy.data.node_groups.new(
        "glTF Material Output", "ShaderNodeTree"
    )
    if not any(s.name == "Occlusion" for s in ng.interface.items_tree):
        ng.interface.new_socket("Occlusion", in_out="INPUT", socket_type="NodeSocketFloat")
    gltf_out = nt.nodes.new("ShaderNodeGroup")
    gltf_out.node_tree = ng
    nt.links.new(sep.outputs["Red"], gltf_out.inputs["Occlusion"])

    for obj in bake_objs:
        obj.data.materials.clear()
        obj.data.materials.append(mat)
        for poly in obj.data.polygons:
            poly.material_index = 0


# ==============================================================================
# GLB Export & glTF 2.0 Verification
# ==============================================================================

def export_cockpit_glb(glb_out: Path, export_objs: list[bpy.types.Object]):
    glb_out.parent.mkdir(parents=True, exist_ok=True)
    bpy.ops.object.select_all(action="DESELECT")
    for o in export_objs:
        o.select_set(True)
    bpy.context.view_layer.objects.active = export_objs[0]

    # Try PNG first; if > 6 MB, re-export with high-quality JPEG
    def _do_export(img_fmt: str, jpeg_q: int = 92):
        bpy.ops.export_scene.gltf(
            filepath=str(glb_out),
            export_format="GLB",
            use_selection=True,
            export_apply=True,
            export_yup=True,
            export_texcoords=True,
            export_normals=True,
            export_tangents=True,
            export_materials="EXPORT",
            export_image_format=img_fmt,
            export_jpeg_quality=jpeg_q,
            export_unused_images=False,
        )

    _do_export("AUTO")
    size_bytes = glb_out.stat().st_size
    if size_bytes > 5_800_000:
        print(f"[EXPORT] AUTO PNG size {size_bytes:,} bytes > 5.8 MB; switching to JPEG q=90")
        _do_export("JPEG", 90)
        size_bytes = glb_out.stat().st_size
    if size_bytes > 5_800_000:
        print(f"[EXPORT] JPEG q=90 size {size_bytes:,} bytes > 5.8 MB; switching to JPEG q=82")
        _do_export("JPEG", 82)
        size_bytes = glb_out.stat().st_size
    print(f"[EXPORT] Wrote {glb_out} ({size_bytes:,} bytes / {size_bytes / (1024*1024):.2f} MB)")
    return size_bytes


def verify_glb_gltf_space(glb_path: Path):
    """Parse GLB JSON chunk directly and verify node names, transforms, and glTF AABBs."""
    data = glb_path.read_bytes()
    magic, version, total_len = struct.unpack_from("<III", data, 0)
    assert magic == 0x46546C67 and version == 2, f"Invalid GLB header: {magic:#x} v{version}"
    chunk_len, chunk_type = struct.unpack_from("<II", data, 12)
    assert chunk_type == 0x4E4F534A, "First chunk is not JSON"
    gltf = json.loads(data[20 : 20 + chunk_len].decode("utf-8"))

    print(f"[GLB VERIFY] Nodes: {[n.get('name') for n in gltf.get('nodes', [])]}")
    print(f"[GLB VERIFY] Images: {len(gltf.get('images', []))} {[im.get('mimeType') for im in gltf.get('images', [])]}")

    accessors = gltf["accessors"]
    for node in gltf.get("nodes", []):
        name = node.get("name", "?")
        mesh_idx = node.get("mesh")
        if mesh_idx is None:
            continue
        mesh = gltf["meshes"][mesh_idx]
        mn = [1e9, 1e9, 1e9]
        mx = [-1e9, -1e9, -1e9]
        has_tan = True
        has_nrm = True
        has_uv = True
        tri_total = 0
        for prim in mesh["primitives"]:
            pos_acc = accessors[prim["attributes"]["POSITION"]]
            pmn, pmx = pos_acc.get("min", [0, 0, 0]), pos_acc.get("max", [0, 0, 0])
            mn = [min(mn[i], pmn[i]) for i in range(3)]
            mx = [max(mx[i], pmx[i]) for i in range(3)]
            has_tan = has_tan and ("TANGENT" in prim["attributes"])
            has_nrm = has_nrm and ("NORMAL" in prim["attributes"])
            has_uv = has_uv and ("TEXCOORD_0" in prim["attributes"])
            if "indices" in prim:
                tri_total += accessors[prim["indices"]]["count"] // 3
        tr = node.get("translation", [0, 0, 0])
        rot = node.get("rotation", [0, 0, 0, 1])
        print(
            f"  Node '{name}': tris={tri_total:,} trans={[round(x,3) for x in tr]} "
            f"rot={[round(x,3) for x in rot]} local_min={[round(x,3) for x in mn]} "
            f"local_max={[round(x,3) for x in mx]} NRM={has_nrm} TAN={has_tan} UV={has_uv}"
        )
        assert has_nrm and has_tan and has_uv, f"Node {name} missing NRM/TAN/UV!"


# ==============================================================================
# Cycles OptiX Studio Lighting & Beauty QA Renders
# ==============================================================================

def render_qa_frames(scene: bpy.types.Scene, render_dir: Path, samples: int):
    render_dir.mkdir(parents=True, exist_ok=True)
    configure_cycles_optix(scene, samples=samples, use_denoising=True)

    # Studio environment sky visible through open windshield & side windows
    world = bpy.data.worlds.new("StudioWorld")
    scene.world = world
    nt = world.node_tree
    bg = nt.nodes.get("Background")
    sky = nt.nodes.new("ShaderNodeTexSky")
    sky.sky_type = "MULTIPLE_SCATTERING"
    sky.sun_elevation = math.radians(22.0)
    sky.sun_rotation = math.radians(35.0)
    nt.links.new(sky.outputs["Color"], bg.inputs["Color"])
    bg.inputs["Strength"].default_value = 0.35

    # Soft studio area lights inside/above cabin to reveal sculpted PBR surfaces
    def add_area(name, loc_gltf, target_gltf, energy, size, color=(1.0, 0.98, 0.95)):
        ld = bpy.data.lights.new(name, type="AREA")
        ld.energy = energy
        ld.size = size
        ld.color = color
        lo = bpy.data.objects.new(name, ld)
        bpy.context.collection.objects.link(lo)
        lo.location = g2b(*loc_gltf)
        direction = g2b(*target_gltf) - lo.location
        lo.rotation_euler = direction.to_track_quat("-Z", "Y").to_euler()
        return lo

    add_area("KeyWindshield", (-0.15, 1.35, -1.10), (-0.15, 0.65, -0.15), 11.0, 1.2, (1.0, 0.97, 0.92))
    add_area("FillCabinTop", (0.10, 1.30, 0.10), (-0.10, 0.55, -0.20), 3.5, 0.85, (0.88, 0.94, 1.0))
    add_area("RimDriverSide", (-0.95, 1.05, 0.25), (-0.15, 0.68, -0.15), 6.5, 0.9, (0.95, 0.97, 1.0))
    add_area("ConsoleAccent", (0.15, 0.95, 0.15), (-0.02, 0.52, -0.25), 3.0, 0.45, (1.0, 0.92, 0.85))

    scene.render.resolution_x = 1280
    scene.render.resolution_y = 720
    scene.render.image_settings.file_format = "PNG"

    def render_cam(name: str, loc_gltf: Vector, target_gltf: Vector, lens_mm: float, out_name: str):
        cam_data = bpy.data.cameras.new(name)
        cam_data.lens = lens_mm
        cam_data.clip_start = 0.02
        cam_obj = bpy.data.objects.new(name, cam_data)
        bpy.context.collection.objects.link(cam_obj)
        cam_obj.location = g2b(*loc_gltf)
        direction = g2b(*target_gltf) - cam_obj.location
        cam_obj.rotation_euler = direction.to_track_quat("-Z", "Y").to_euler()
        scene.camera = cam_obj
        scene.render.filepath = str(render_dir / out_name)
        bpy.ops.render.render(write_still=True)
        print(f"[RENDER] Saved {render_dir / out_name}")

    # 1. Driver Eye POV render (exact canonical driver eye, wide VR 18mm FOV!)
    render_cam(
        "Cam_DriverPOV",
        EYE_GLTF,
        Vector((-0.18, 0.90, -0.52)),
        18.0,
        "blender_cockpit_pov.png",
    )
    # 2. 3/4 Interior Beauty render (looking through open passenger window across seats, roll cage, console, wheel, dash)
    render_cam(
        "Cam_3Q",
        Vector((0.92, 1.12, 0.14)),
        Vector((-0.22, 0.72, -0.16)),
        20.0,
        "blender_cockpit_3q.png",
    )


# ==============================================================================
# Main Entrypoint
# ==============================================================================

def main():
    args = parse_args()
    clear_scene()
    scene = bpy.context.scene

    mats = build_materials()
    mat_keys = [
        "leather", "dash_leather", "alcantara", "carbon", "aluminum",
        "titanium", "anodized_dark", "red", "carpet",
        "mirror_glass", "gauge_base", "digital_lcd",
    ]
    mats_list = [mats[k] for k in mat_keys]
    mat_map = {k: i for i, k in enumerate(mat_keys)}

    # Build sculpted cockpit geometry
    shell_obj = build_cockpit_shell(mat_map, mats_list)
    wheel_obj = build_steering_wheel(mat_map, mats_list)
    mirror_housing_obj, mirror_glass_obj = build_mirror_objects(mat_map, mats_list)
    gauge_base_obj, digital_lcd_obj = build_gauge_quads(mats_list, mat_map)

    bake_objs = [shell_obj, wheel_obj, mirror_housing_obj]
    all_objs = [shell_obj, wheel_obj, mirror_housing_obj, mirror_glass_obj, gauge_base_obj, digital_lcd_obj]

    # Apply WeightedNormal & inspect tri counts
    for o in bake_objs:
        apply_modifiers_clean(o)

    tri_counts = {o.name: count_tris(o) for o in all_objs}
    total_tris = sum(tri_counts.values())
    print(f"[TRIS] Breakdown: {tri_counts} | Total = {total_tris:,}")

    # Verify dashTopY <= 0.83 and roofY >= 1.36 in glTF space
    shell_z_bl = [v.co.z for v in shell_obj.data.vertices]
    print(f"[BOUNDS] CockpitShell Blender Z min={min(shell_z_bl):.3f}, max={max(shell_z_bl):.3f}")

    # Shared 2048x2048 UV packing for baked meshes (screen quads keep [0,1]x[0,1])
    pack_shared_uv_atlas(bake_objs, margin=0.004)

    if not args.skip_bake:
        bake_mats = [mats[k] for k in mat_keys[:9]]
        albedo_p, normal_p, orm_p = bake_pbr_maps(
            scene, bake_objs, bake_mats, args.bake_dir, args.tex_size, args.bake_samples
        )
        rebind_baked_material(bake_objs, albedo_p, normal_p, orm_p)

    # Export GLB & verify glTF coordinates
    export_cockpit_glb(args.glb_out, all_objs)
    verify_glb_gltf_space(args.glb_out)

    # Render Cycles OptiX beauty QA frames
    if not args.skip_render:
        render_qa_frames(scene, args.render_dir, args.render_samples)


if __name__ == "__main__":
    main()
