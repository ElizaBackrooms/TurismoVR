"""
TurismoVR v6 — Modular Custom Parts Generator & Cycles OptiX QA Showcase
Target: Blender 5.1.2 (Cycles OPTIX GPU, AgX - Punchy)

Exports `app/src/main/assets/cockpit/custom_parts.glb` (<= 3.0 MB) containing:
- 5 Custom Steering Wheels (centered at local (0,0,0), XY plane in glTF facing +Z, outer R=0.165m):
    WHEEL_JDM_3SPOKE, WHEEL_CARBON_GT3, WHEEL_VINTAGE_WOOD, WHEEL_DRIFT_SUEDE, WHEEL_F1_YOKE
- 6 Custom Wheel Rims (centered at (0,0,0), axle=X, outer face=+X, unit outer radius=1.0 in YZ):
    RIM_TE37_6SPOKE, RIM_STAR_5SPOKE, RIM_BBS_MESH, RIM_WATANABE_8SPOKE, RIM_AERO_TURBINE, RIM_TRACK_10SPOKE
- 10 Cabin Accessories, Switch Panels & Shift Knobs (canonical jdm_gt_cockpit.glb glTF space):
    ACC_MIRROR_CHARM, ACC_DASH_MASCOT, ACC_BOOST_POD, ACC_TURBO_TIMER,
    SWITCH_CARBON_TOGGLE, SWITCH_RALLY_BREAKER, SWITCH_NEON_CYBER,
    KNOB_TITANIUM_BALL, KNOB_KATANA_HILT, KNOB_CARBON_PISTOL
"""

from __future__ import annotations

import json
import math
import struct
import sys
from pathlib import Path

import bmesh
import bpy
from mathutils import Euler, Matrix, Vector


SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent.parent
DEFAULT_GLB_OUT = REPO_ROOT / "app" / "src" / "main" / "assets" / "cockpit" / "custom_parts.glb"
DEFAULT_COCKPIT_GLB = REPO_ROOT / "app" / "src" / "main" / "assets" / "cockpit" / "jdm_gt_cockpit.glb"
DEFAULT_RENDER_DIR = Path(r"C:\Users\flowp\.gemini\antigravity\brain\1b316aa9-c19d-4c11-af39-81d573d28db3")


def parse_args():
    argv = sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []
    import argparse

    p = argparse.ArgumentParser(description="Build TurismoVR v6 custom_parts.glb")
    p.add_argument("--glb-out", type=Path, default=DEFAULT_GLB_OUT)
    p.add_argument("--cockpit-glb", type=Path, default=DEFAULT_COCKPIT_GLB)
    p.add_argument("--render-dir", type=Path, default=DEFAULT_RENDER_DIR)
    p.add_argument("--render-samples", type=int, default=48)
    p.add_argument("--skip-render", action="store_true")
    return p.parse_args(argv)


# ==============================================================================
# Coordinate Helpers: glTF (+X right, +Y up, +Z back) <-> Blender (+X right, +Y fwd, +Z up)
# ==============================================================================

def g2b(gx: float, gy: float, gz: float) -> Vector:
    return Vector((gx, -gz, gy))


def clear_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)


def configure_cycles_optix(scene: bpy.types.Scene, samples: int = 48):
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
        raise RuntimeError("OPTIX GPU device not found!")
    scene.cycles.device = "GPU"
    scene.cycles.samples = samples
    scene.cycles.use_adaptive_sampling = True
    scene.cycles.adaptive_threshold = 0.02
    scene.cycles.use_denoising = True
    scene.cycles.denoiser = "OPTIX"
    scene.view_settings.view_transform = "AgX"
    scene.view_settings.look = "AgX - Punchy"
    scene.view_settings.exposure = 0.0


# ==============================================================================
# Solid PBR Materials (Principled BSDF v2, Blender 5.1.2 clean)
# ==============================================================================

def _pbr_mat(name: str, base_rgba, metallic: float = 0.0, roughness: float = 0.45,
             coat: float = 0.0, emissive=None, emit_strength: float = 0.0) -> bpy.types.Material:
    mat = bpy.data.materials.new(name)
    bsdf = mat.node_tree.nodes.get("Principled BSDF")
    bsdf.inputs["Base Color"].default_value = base_rgba
    bsdf.inputs["Metallic"].default_value = metallic
    bsdf.inputs["Roughness"].default_value = roughness
    bsdf.inputs["Coat Weight"].default_value = coat
    if emissive is not None and emit_strength > 0.0:
        bsdf.inputs["Emission Color"].default_value = emissive
        bsdf.inputs["Emission Strength"].default_value = emit_strength
    return mat


def build_materials() -> tuple[list[bpy.types.Material], dict[str, int]]:
    specs = [
        ("leather",       (0.024, 0.026, 0.030, 1.0), 0.00, 0.56, 0.00, None, 0.0),
        ("suede",         (0.030, 0.032, 0.038, 1.0), 0.00, 0.88, 0.00, None, 0.0),
        ("carbon",        (0.042, 0.046, 0.052, 1.0), 0.08, 0.24, 0.65, None, 0.0),
        ("aluminum",      (0.760, 0.785, 0.820, 1.0), 1.00, 0.22, 0.00, None, 0.0),
        ("chrome",        (0.900, 0.915, 0.940, 1.0), 1.00, 0.12, 0.00, None, 0.0),
        ("anodized",      (0.110, 0.115, 0.125, 1.0), 0.90, 0.30, 0.00, None, 0.0),
        ("titanium",      (0.460, 0.480, 0.540, 1.0), 1.00, 0.28, 0.00, None, 0.0),
        ("burnt_ti",      (0.280, 0.360, 0.620, 1.0), 1.00, 0.22, 0.15, None, 0.0),
        ("gold_brass",    (0.820, 0.610, 0.180, 1.0), 1.00, 0.24, 0.00, None, 0.0),
        ("wood",          (0.260, 0.095, 0.035, 1.0), 0.00, 0.22, 0.75, None, 0.0),
        ("racing_red",    (0.420, 0.016, 0.020, 1.0), 0.00, 0.48, 0.00, None, 0.0),
        ("rally_yellow",  (0.820, 0.580, 0.030, 1.0), 0.00, 0.40, 0.00, None, 0.0),
        ("white_ivory",   (0.840, 0.830, 0.800, 1.0), 0.00, 0.45, 0.00, None, 0.0),
        ("dial_dark",     (0.015, 0.018, 0.022, 1.0), 0.00, 0.25, 0.30, None, 0.0),
        ("emit_red",      (0.750, 0.040, 0.040, 1.0), 0.00, 0.30, 0.00, (1.00, 0.12, 0.08, 1.0), 2.5),
        ("emit_cyan",     (0.060, 0.680, 0.850, 1.0), 0.00, 0.25, 0.00, (0.12, 0.85, 1.00, 1.0), 2.8),
        ("emit_amber",    (0.850, 0.450, 0.040, 1.0), 0.00, 0.25, 0.00, (1.00, 0.55, 0.05, 1.0), 2.4),
        ("emit_magenta",  (0.780, 0.080, 0.580, 1.0), 0.00, 0.25, 0.00, (0.95, 0.15, 0.75, 1.0), 2.5),
        # Tint-ready rim materials (spokes stay bright neutral silver-white for runtime finish tint!)
        ("rim_spoke",     (0.940, 0.945, 0.955, 1.0), 0.86, 0.20, 0.00, None, 0.0),
        ("rim_barrel",    (0.150, 0.155, 0.170, 1.0), 0.82, 0.34, 0.00, None, 0.0),
        ("brake_rotor",   (0.420, 0.440, 0.470, 1.0), 0.95, 0.30, 0.00, None, 0.0),
        # v7 Viral Mirror Charm vibrant PBR materials
        ("hot_pink",      (0.860, 0.140, 0.420, 1.0), 0.00, 0.34, 0.30, None, 0.0),
        ("pine_green",    (0.035, 0.340, 0.110, 1.0), 0.00, 0.68, 0.00, None, 0.0),
        ("nos_blue",      (0.030, 0.220, 0.780, 1.0), 0.88, 0.20, 0.35, None, 0.0),
        ("bronze_te37",   (0.440, 0.280, 0.130, 1.0), 0.88, 0.26, 0.00, None, 0.0),
        ("gloss_black",   (0.012, 0.013, 0.016, 1.0), 0.00, 0.08, 0.85, None, 0.0),
        ("disco_mirror",  (0.960, 0.970, 0.990, 1.0), 1.00, 0.05, 0.00, None, 0.0),
        ("duck_yellow",   (0.920, 0.680, 0.025, 1.0), 0.00, 0.36, 0.15, None, 0.0),
        ("duck_orange",   (0.880, 0.240, 0.020, 1.0), 0.00, 0.38, 0.00, None, 0.0),
        ("shiba_tan",     (0.680, 0.340, 0.095, 1.0), 0.00, 0.62, 0.00, None, 0.0),
    ]
    mats = [_pbr_mat(f"MAT_{k}", c, m, r, ct, em, es) for k, c, m, r, ct, em, es in specs]
    mat_map = {k: idx for idx, (k, *_) in enumerate(specs)}
    return mats, mat_map


# ==============================================================================
# BMesh Geometry Builders
# ==============================================================================

def _new_bm_obj(name: str, mats: list[bpy.types.Material]):
    mesh = bpy.data.meshes.new(name)
    obj = bpy.data.objects.new(name, mesh)
    bpy.context.collection.objects.link(obj)
    for m in mats:
        obj.data.materials.append(m)
    bm = bmesh.new(use_operators=True)
    return obj, mesh, bm


def _finalize_bm_obj(obj: bpy.types.Object, mesh: bpy.types.Mesh, bm: bmesh.types.BMesh,
                     smooth_angle_deg: float = 42.0):
    try:
        bmesh.ops.remove_doubles(bm, verts=bm.verts[:], dist=1e-5)
        bmesh.ops.recalc_face_normals(bm, faces=bm.faces[:])
        bm.normal_update()
        bm.to_mesh(mesh)
    finally:
        bm.free()

    # Keep only used material slots so GLB stays super lean (preserve per-face material_index!)
    used_mats = sorted({p.material_index for p in mesh.polygons})
    if used_mats:
        remap = {old_i: new_i for new_i, old_i in enumerate(used_mats)}
        remapped = [remap[p.material_index] for p in mesh.polygons]
        old_list = [mesh.materials[i] for i in used_mats]
        mesh.materials.clear()
        for m in old_list:
            mesh.materials.append(m)
        mesh.polygons.foreach_set("material_index", remapped)

    if not mesh.uv_layers:
        mesh.uv_layers.new(name="UVMap")

    mesh.polygons.foreach_set("use_smooth", [True] * len(mesh.polygons))
    mesh.set_sharp_from_angle(angle=math.radians(smooth_angle_deg))
    mesh.update()

    # Explicit Triangulate + WeightedNormal so glTF tangents compute cleanly
    bpy.context.view_layer.objects.active = obj
    bpy.ops.object.select_all(action="DESELECT")
    obj.select_set(True)
    tri = obj.modifiers.new("Triangulate", "TRIANGULATE")
    tri.quad_method = "BEAUTY"
    tri.ngon_method = "BEAUTY"
    wn = obj.modifiers.new("WeightedNormal", "WEIGHTED_NORMAL")
    wn.mode = "FACE_AREA_WITH_ANGLE"
    wn.weight = 65
    wn.keep_sharp = True
    for mod in list(obj.modifiers):
        bpy.ops.object.modifier_apply(modifier=mod.name)


def _add_loft_grid(bm: bmesh.types.BMesh, grid_pts: list[list[Vector]], mat_idx: int,
                   closed_u: bool = False, closed_v: bool = False, cap_ends: bool = False):
    nu = len(grid_pts)
    nv = len(grid_pts[0])
    vgrid = [[bm.verts.new(p) for p in row] for row in grid_pts]
    u_lim = nu if closed_u else nu - 1
    v_lim = nv if closed_v else nv - 1
    for i in range(u_lim):
        ni = (i + 1) % nu
        for j in range(v_lim):
            nj = (j + 1) % nv
            verts = [vgrid[i][j], vgrid[ni][j], vgrid[ni][nj], vgrid[i][nj]]
            if len(set(verts)) < 3:
                continue
            try:
                f = bm.faces.new(verts)
                f.material_index = mat_idx
            except ValueError:
                pass
    if cap_ends and not closed_u and closed_v:
        for row in (vgrid[0], list(reversed(vgrid[-1]))):
            try:
                f = bm.faces.new(row)
                f.material_index = mat_idx
            except ValueError:
                pass


def _add_tube_path(bm: bmesh.types.BMesh, points: list[Vector], radii: list[float] | float,
                   segs: int, mat_idx: int, cap: bool = True, closed_loop: bool = False):
    n = len(points)
    if n < 2:
        return
    r_list = [float(radii)] * n if isinstance(radii, (int, float)) else radii
    tangents = []
    for i in range(n):
        if closed_loop:
            t = points[(i + 1) % n] - points[(i - 1) % n]
        elif i == 0:
            t = points[1] - points[0]
        elif i == n - 1:
            t = points[-1] - points[-2]
        else:
            t = points[i + 1] - points[i - 1]
        tangents.append(t.normalized() if t.length > 1e-6 else Vector((0.0, 0.0, 1.0)))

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
        rings.append([
            points[i] + (normal * math.cos(math.tau * s / segs) + binormal * math.sin(math.tau * s / segs)) * r
            for s in range(segs)
        ])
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
    for f in bm.faces:
        if all(v in vert_set for v in f.verts):
            f.material_index = mat_idx
    if bevel_r > 1e-5:
        edges = [e for e in bm.edges if all(v in vert_set for v in e.verts)]
        bmesh.ops.bevel(
            bm, geom=edges, offset=bevel_r, offset_type="OFFSET",
            profile_type="SUPERELLIPSE", segments=segs, profile=0.5,
            affect="EDGES", clamp_overlap=True, material=-1,
        )


def _add_lathe_ring(bm: bmesh.types.BMesh, center_bl: Vector, rot_euler: Euler,
                    profile_rz: list[tuple[float, float]], segs: int, mat_idx: int):
    grid = []
    rmat = rot_euler.to_matrix()
    for s in range(segs):
        ang = math.tau * s / segs
        ca, sa = math.cos(ang), math.sin(ang)
        grid.append([center_bl + rmat @ Vector((r * ca, r * sa, lz)) for r, lz in profile_rz])
    _add_loft_grid(bm, grid, mat_idx, closed_u=True, closed_v=False)


def _add_uv_sphere(bm: bmesh.types.BMesh, center_bl: Vector, radius_vec: Vector,
                   mat_idx: int, u_segs: int = 16, v_segs: int = 12):
    res = bmesh.ops.create_uvsphere(bm, u_segments=u_segs, v_segments=v_segs, radius=1.0)
    verts = res["verts"]
    mat_s = Matrix.Diagonal((radius_vec.x, radius_vec.y, radius_vec.z, 1.0))
    bmesh.ops.transform(bm, matrix=Matrix.Translation(center_bl) @ mat_s, verts=verts)
    vset = set(verts)
    for f in bm.faces:
        if all(v in vset for v in f.verts):
            f.material_index = mat_idx


# ==============================================================================
# 1. Five Custom Steering Wheels (Centered at (0,0,0), XY plane glTF, R_outer=0.165m)
# ==============================================================================

def _build_wheel_hub_and_paddles(bm, mat_map, dish_y: float = 0.0, hub_mat: str = "anodized",
                                 crest_mat: str = "racing_red", has_paddles: bool = True):
    """Common crisp hub boss, 6 Allen bolts, center badge, and optional carbon paddle shifters."""
    rot_w = Euler((math.radians(-90.0), 0.0, 0.0), "XYZ")
    _add_lathe_ring(
        bm, Vector((0.0, dish_y, 0.0)), rot_w,
        [(0.0, 0.034 - dish_y * 0.5), (0.036, 0.034 - dish_y * 0.5), (0.044, 0.008),
         (0.046, -0.008), (0.038, -0.014), (0.0, -0.014)],
        22, mat_map[hub_mat],
    )
    # 6 socket-head bolts
    for bi in range(6):
        ba = math.tau * bi / 6.0 + math.radians(30.0)
        _add_lathe_ring(
            bm, Vector((0.030 * math.cos(ba), dish_y - 0.0145, 0.030 * math.sin(ba))),
            rot_w, [(0.0, 0.0025), (0.0025, 0.0025), (0.0028, 0.0), (0.0, 0.0)],
            8, mat_map["chrome"],
        )
    # Center emblem
    _add_lathe_ring(
        bm, Vector((0.0, dish_y - 0.0145, 0.0)), rot_w,
        [(0.0, 0.0028), (0.015, 0.0028), (0.0165, 0.0), (0.0, 0.0)],
        16, mat_map[crest_mat],
    )
    if has_paddles:
        for side in (-1.0, 1.0):
            _add_beveled_box(
                bm, Vector((side * 0.090, 0.032, 0.014)), Vector((0.030, 0.0045, 0.088)),
                Euler((0.0, side * 0.14, side * 0.10), "XYZ"), 0.0015, mat_map["carbon"], 2,
            )
            _add_beveled_box(
                bm, Vector((side * 0.095, 0.030, 0.048)), Vector((0.012, 0.005, 0.012)),
                Euler((0.0, side * 0.14, side * 0.10), "XYZ"), 0.001, mat_map["racing_red"], 1,
            )


def _build_full_rim(bm, mat_map, R_center: float, tube_r: float, major_segs: int, minor_segs: int,
                    rim_mat: str, band_mat: str | None, dish_y: float = 0.0,
                    flat_bottom: float = 0.0, rivets: bool = False):
    rings = []
    ring_mats = []
    for i in range(major_segs):
        ang = math.tau * i / major_segs
        ca, sa = math.cos(ang), math.sin(ang)
        swell = (
            math.exp(-((ang - 0.44) ** 2) * 18.0)
            + math.exp(-((ang - (math.pi - 0.44)) ** 2) * 18.0)
        )
        tr = tube_r * (1.0 + 0.18 * swell)
        bf = math.exp(-((ang - 1.5 * math.pi) ** 2) * 20.0) * flat_bottom
        rc = R_center * (1.0 - bf)
        center = Vector((rc * ca, dish_y, rc * sa))
        radial = Vector((ca, 0.0, sa))
        axial = Vector((0.0, -1.0, 0.0))

        is_band = (band_mat is not None) and (abs(ang - math.pi * 0.5) < (math.tau / major_segs) * 1.15)
        ring_mats.append(mat_map[band_mat] if is_band else mat_map[rim_mat])
        rings.append([
            center + radial * (tr * 0.94 * math.cos(math.tau * j / minor_segs))
            + axial * (tr * 1.08 * math.sin(math.tau * j / minor_segs))
            for j in range(minor_segs)
        ])

    vgrid = [[bm.verts.new(p) for p in row] for row in rings]
    for i in range(major_segs):
        ni = (i + 1) % major_segs
        m_idx = ring_mats[i] if (ring_mats[i] == ring_mats[ni]) else mat_map[rim_mat]
        for j in range(minor_segs):
            nj = (j + 1) % minor_segs
            f = bm.faces.new([vgrid[i][j], vgrid[ni][j], vgrid[ni][nj], vgrid[i][nj]])
            f.material_index = m_idx

    if rivets:
        rot_w = Euler((math.radians(-90.0), 0.0, 0.0), "XYZ")
        for ri in range(12):
            ra = math.tau * ri / 12.0
            _add_lathe_ring(
                bm, Vector((R_center * math.cos(ra), dish_y - tube_r * 1.02, R_center * math.sin(ra))),
                rot_w, [(0.0, 0.002), (0.0022, 0.002), (0.0024, 0.0)], 6, mat_map["gold_brass"],
            )


def build_steering_wheels(mats, mat_map) -> list[bpy.types.Object]:
    wheels = []

    # 1. WHEEL_JDM_3SPOKE (Deep-dish 90s JDM 3-spoke, outer R=0.165m)
    obj, mesh, bm = _new_bm_obj("WHEEL_JDM_3SPOKE", mats)
    dish = -0.036  # Rim sits closer to driver (-Y in Blender = +Z in glTF)
    _build_full_rim(bm, mat_map, 0.149, 0.016, 44, 12, "leather", "racing_red", dish_y=dish)
    for ang_deg in (180.0, 0.0, -90.0):
        a = math.radians(ang_deg)
        dir_xz = Vector((math.cos(a), 0.0, math.sin(a)))
        p0 = dir_xz * 0.036 + Vector((0.0, 0.004, 0.0))
        p1 = dir_xz * 0.136 + Vector((0.0, dish + 0.002, 0.0))
        mid = (p0 + p1) * 0.5
        dv = p1 - p0
        yaw_y = math.atan2(dir_xz.x, dir_xz.z)
        pitch_x = math.atan2(-dv.y, math.hypot(dv.x, dv.z))
        _add_beveled_box(bm, mid, Vector((0.028, 0.008, dv.length)),
                         Euler((pitch_x, yaw_y, 0.0), "XYZ"), 0.002, mat_map["anodized"], 2)
    _build_wheel_hub_and_paddles(bm, mat_map, dish_y=0.006, hub_mat="anodized", crest_mat="racing_red", has_paddles=True)
    _finalize_bm_obj(obj, mesh, bm)
    wheels.append(obj)

    # 2. WHEEL_CARBON_GT3 (Flat-bottom/top GT3 wheel + 6 rotary dial buttons + paddles)
    obj, mesh, bm = _new_bm_obj("WHEEL_CARBON_GT3", mats)
    # Side Alcantara grips + carbon top/bottom flat sections
    segs_gt3 = 44
    rings = []
    rmats = []
    for i in range(segs_gt3):
        ang = math.tau * i / segs_gt3
        ca, sa = math.cos(ang), math.sin(ang)
        # Flatten top & bottom slightly for GT3 silhouette
        y_scale = 0.84 if abs(sa) > 0.55 else 1.0
        rc = 0.149 * math.hypot(ca, sa * y_scale)
        pt = Vector((0.149 * ca, 0.0, 0.149 * sa * y_scale))
        rad = Vector((ca, 0.0, sa)).normalized()
        ax = Vector((0.0, -1.0, 0.0))
        is_grip = abs(ca) > 0.62
        tr = 0.0165 if is_grip else 0.0135
        rmats.append(mat_map["suede"] if is_grip else mat_map["carbon"])
        rings.append([
            pt + rad * (tr * 0.92 * math.cos(math.tau * j / 12)) + ax * (tr * 1.15 * math.sin(math.tau * j / 12))
            for j in range(12)
        ])
    vg = [[bm.verts.new(p) for p in r] for r in rings]
    for i in range(segs_gt3):
        ni = (i + 1) % segs_gt3
        mi = rmats[i] if rmats[i] == rmats[ni] else mat_map["carbon"]
        for j in range(12):
            nj = (j + 1) % 12
            f = bm.faces.new([vg[i][j], vg[ni][j], vg[ni][nj], vg[i][nj]])
            f.material_index = mi
    # Carbon center plate + 4 colored GT3 buttons
    _add_beveled_box(bm, Vector((0.0, 0.002, -0.012)), Vector((0.185, 0.010, 0.095)), None, 0.004, mat_map["carbon"], 2)
    rot_w = Euler((math.radians(-90.0), 0.0, 0.0), "XYZ")
    for bx, bz, bmat in [(-0.062, 0.016, "emit_cyan"), (0.062, 0.016, "emit_red"),
                         (-0.056, -0.025, "rally_yellow"), (0.056, -0.025, "gold_brass")]:
        _add_lathe_ring(bm, Vector((bx, -0.004, bz)), rot_w,
                        [(0.0, 0.006), (0.0075, 0.006), (0.0085, 0.0)], 10, mat_map[bmat])
    _build_wheel_hub_and_paddles(bm, mat_map, dish_y=0.0, hub_mat="carbon", crest_mat="emit_red", has_paddles=True)
    _finalize_bm_obj(obj, mesh, bm)
    wheels.append(obj)

    # 3. WHEEL_VINTAGE_WOOD (Classic polished mahogany rim + rivets + slotted chrome 3-spoke)
    obj, mesh, bm = _new_bm_obj("WHEEL_VINTAGE_WOOD", mats)
    _build_full_rim(bm, mat_map, 0.151, 0.014, 44, 12, "wood", None, dish_y=-0.015, rivets=True)
    for ang_deg in (192.0, -12.0, -90.0):
        a = math.radians(ang_deg)
        dir_xz = Vector((math.cos(a), 0.0, math.sin(a)))
        perp_xz = Vector((-dir_xz.z, 0.0, dir_xz.x))
        p0 = dir_xz * 0.036 + Vector((0.0, 0.002, 0.0))
        p1 = dir_xz * 0.142 + Vector((0.0, -0.013, 0.0))
        dv = p1 - p0
        yaw_y = math.atan2(dir_xz.x, dir_xz.z)
        pitch_x = math.atan2(-dv.y, math.hypot(dv.x, dv.z))
        for side in (-1.0, 1.0):
            mid = (p0 + p1) * 0.5 + perp_xz * (side * 0.009)
            _add_beveled_box(bm, mid, Vector((0.008, 0.0045, dv.length)),
                             Euler((pitch_x, yaw_y, 0.0), "XYZ"), 0.0012, mat_map["chrome"], 2)
    _build_wheel_hub_and_paddles(bm, mat_map, dish_y=0.004, hub_mat="chrome", crest_mat="gold_brass", has_paddles=False)
    _finalize_bm_obj(obj, mesh, bm)
    wheels.append(obj)

    # 4. WHEEL_DRIFT_SUEDE (Deep-dish matte Alcantara drift wheel + yellow 12-o'clock band)
    obj, mesh, bm = _new_bm_obj("WHEEL_DRIFT_SUEDE", mats)
    dish_d = -0.052
    _build_full_rim(bm, mat_map, 0.149, 0.016, 44, 12, "suede", "rally_yellow", dish_y=dish_d)
    for ang_deg in (185.0, -5.0, -90.0):
        a = math.radians(ang_deg)
        dir_xz = Vector((math.cos(a), 0.0, math.sin(a)))
        p0 = dir_xz * 0.034 + Vector((0.0, 0.006, 0.0))
        p1 = dir_xz * 0.136 + Vector((0.0, dish_d + 0.002, 0.0))
        dv = p1 - p0
        yaw_y = math.atan2(dir_xz.x, dir_xz.z)
        pitch_x = math.atan2(-dv.y, math.hypot(dv.x, dv.z))
        _add_beveled_box(bm, (p0 + p1) * 0.5, Vector((0.026, 0.007, dv.length)),
                         Euler((pitch_x, yaw_y, 0.0), "XYZ"), 0.002, mat_map["aluminum"], 2)
    _build_wheel_hub_and_paddles(bm, mat_map, dish_y=0.010, hub_mat="burnt_ti", crest_mat="rally_yellow", has_paddles=True)
    _finalize_bm_obj(obj, mesh, bm)
    wheels.append(obj)

    # 5. WHEEL_F1_YOKE (Open-top Formula/GT butterfly yoke, R_outer=0.165m, zero top obstruction!)
    obj, mesh, bm = _new_bm_obj("WHEEL_F1_YOKE", mats)
    # Contoured lower U-arc + vertical sculpted grips (spanning angle -195 deg to +15 deg)
    yoke_pts = []
    n_yoke = 26
    for i in range(n_yoke):
        t = i / (n_yoke - 1)
        ang = math.radians(-202.0 + t * 224.0)
        ca, sa = math.cos(ang), math.sin(ang)
        rx = 0.148 * ca
        rz = 0.115 * sa if sa < 0 else 0.075 * sa
        yoke_pts.append(Vector((rx, -0.006, rz)))
    _add_tube_path(bm, yoke_pts, [0.0165 if (0.15 < i / (n_yoke - 1) < 0.85) else 0.0185 for i in range(n_yoke)],
                   12, mat_map["suede"], cap=True, closed_loop=False)
    # Central carbon chassis + shift LED bar + 2 thumb encoders
    _add_beveled_box(bm, Vector((0.0, 0.004, -0.010)), Vector((0.235, 0.012, 0.088)), None, 0.005, mat_map["carbon"], 2)
    for li in range(5):
        lmat = "emit_red" if li >= 3 else "emit_cyan"
        _add_beveled_box(bm, Vector(((li - 2) * 0.016, -0.003, 0.028)), Vector((0.010, 0.004, 0.006)),
                         None, 0.001, mat_map[lmat], 1)
    _build_wheel_hub_and_paddles(bm, mat_map, dish_y=0.002, hub_mat="carbon", crest_mat="emit_cyan", has_paddles=True)
    _finalize_bm_obj(obj, mesh, bm)
    wheels.append(obj)

    return wheels


# ==============================================================================
# 2. Six Custom 3D Wheel Rims (Centered at (0,0,0), Axle=X, OuterFace=+X, Unit R=1.0)
# ==============================================================================

def _add_rim_barrel_and_brake(bm: bmesh.types.BMesh, mat_map: dict[str, int],
                              half_w: float = 0.40, lip_depth: float = 0.14, segs: int = 32):
    """Build exact unit-radius (R=1.0 in YZ) outer lip + inner barrel + drilled brake rotor + 5-lug hub."""
    rot_x = Euler((0.0, math.radians(90.0), 0.0), "XYZ")
    # Outer stepped lip (tintable rim_spoke) & inner barrel (rim_barrel)
    lip_prof = [
        (0.92, half_w - lip_depth),
        (0.95, half_w - 0.02),
        (1.00, half_w),
        (1.00, half_w - 0.06),
        (0.96, half_w - 0.08),
    ]
    _add_lathe_ring(bm, Vector((0.0, 0.0, 0.0)), rot_x, lip_prof, segs, mat_map["rim_spoke"])
    barrel_prof = [
        (0.96, half_w - 0.08),
        (0.94, -half_w + 0.05),
        (1.00, -half_w),
        (0.92, -half_w),
        (0.88, -half_w + 0.06),
        (0.88, half_w - lip_depth),
    ]
    _add_lathe_ring(bm, Vector((0.0, 0.0, 0.0)), rot_x, barrel_prof, segs, mat_map["rim_barrel"])

    # Recessed 5-lug center hub
    hub_prof = [
        (0.00, 0.14),
        (0.24, 0.14),
        (0.29, 0.20),
        (0.30, 0.02),
        (0.00, 0.02),
    ]
    _add_lathe_ring(bm, Vector((0.0, 0.0, 0.0)), rot_x, hub_prof, 20, mat_map["rim_spoke"])
    # Center cap
    _add_lathe_ring(bm, Vector((0.0, 0.0, 0.0)), rot_x,
                    [(0.0, 0.19), (0.11, 0.19), (0.12, 0.14), (0.0, 0.14)], 16, mat_map["anodized"])
    # 5 Chrome lug nuts
    for li in range(5):
        la = math.tau * li / 5.0
        _add_lathe_ring(bm, Vector((0.0, 0.19 * math.cos(la), 0.19 * math.sin(la))), rot_x,
                        [(0.0, 0.21), (0.032, 0.21), (0.036, 0.13), (0.0, 0.13)], 6, mat_map["chrome"])
    # Inner ventilated brake rotor disc (R=0.72)
    _add_lathe_ring(bm, Vector((0.0, 0.0, 0.0)), rot_x,
                    [(0.28, -0.05), (0.72, -0.05), (0.72, -0.13), (0.28, -0.13)], 24, mat_map["brake_rotor"])


def _add_spoke_strut(bm: bmesh.types.BMesh, p0: Vector, p1: Vector, width: float, thick: float,
                     mat_idx: int, bevel_r: float = 0.012):
    dv = p1 - p0
    mid = (p0 + p1) * 0.5
    # Align local Z along dv in YZ plane, local X along axle
    ang_x = math.atan2(dv.y, dv.z)
    tilt_y = math.atan2(-dv.x, math.hypot(dv.y, dv.z))
    _add_beveled_box(bm, mid, Vector((thick, width, dv.length)),
                     Euler((0.0, tilt_y, 0.0), "XYZ") if abs(dv.z) < 1e-6 else Euler((-ang_x, 0.0, 0.0), "XYZ"),
                     bevel_r, mat_idx, 1)


def _add_radial_spoke(bm: bmesh.types.BMesh, angle_rad: float, r0: float, r1: float,
                      x0: float, x1: float, w: float, thick: float, mat_idx: int,
                      tangent_off: float = 0.0):
    """Add a clean concave spoke in the YZ plane at `angle_rad` with exact orientation."""
    ca, sa = math.cos(angle_rad), math.sin(angle_rad)
    rad_yz = Vector((0.0, ca, sa))
    tan_yz = Vector((0.0, -sa, ca))
    p0 = Vector((x0, 0.0, 0.0)) + rad_yz * r0 + tan_yz * tangent_off
    p1 = Vector((x1, 0.0, 0.0)) + rad_yz * r1 + tan_yz * tangent_off
    dv = p1 - p0
    mid = (p0 + p1) * 0.5
    # Build orthonormal frame: Z_loc = dv.normalized(), Y_loc = tan_yz, X_loc = Y_loc x Z_loc
    z_ax = dv.normalized()
    y_ax = tan_yz.normalized()
    x_ax = y_ax.cross(z_ax).normalized()
    rot_m = Matrix((x_ax, y_ax, z_ax)).transposed()
    _add_beveled_box(bm, mid, Vector((thick, w, dv.length)), rot_m.to_euler("XYZ"), 0.010, mat_idx, 1)


def build_custom_rims(mats, mat_map) -> list[bpy.types.Object]:
    rims = []

    # 1. RIM_TE37_6SPOKE (Iconic 6 broad concave spokes)
    obj, mesh, bm = _new_bm_obj("RIM_TE37_6SPOKE", mats)
    _add_rim_barrel_and_brake(bm, mat_map, lip_depth=0.14)
    for i in range(6):
        _add_radial_spoke(bm, math.tau * i / 6.0, 0.24, 0.94, 0.14, 0.28, 0.17, 0.09, mat_map["rim_spoke"])
    _finalize_bm_obj(obj, mesh, bm)
    rims.append(obj)

    # 2. RIM_STAR_5SPOKE (Muscular 5-spoke tapered star + deep stepped dish)
    obj, mesh, bm = _new_bm_obj("RIM_STAR_5SPOKE", mats)
    _add_rim_barrel_and_brake(bm, mat_map, lip_depth=0.18)
    for i in range(5):
        a = math.tau * i / 5.0
        _add_radial_spoke(bm, a, 0.24, 0.92, 0.16, 0.26, 0.19, 0.095, mat_map["rim_spoke"])
        # Twin inner rib relief
        for sgn in (-1.0, 1.0):
            _add_radial_spoke(bm, a, 0.28, 0.88, 0.18, 0.27, 0.045, 0.04, mat_map["rim_spoke"], tangent_off=sgn * 0.05)
    _finalize_bm_obj(obj, mesh, bm)
    rims.append(obj)

    # 3. RIM_BBS_MESH (8-pair Y-mesh split spokes + rim bolts + deep stepped dish)
    obj, mesh, bm = _new_bm_obj("RIM_BBS_MESH", mats)
    _add_rim_barrel_and_brake(bm, mat_map, lip_depth=0.20)
    for i in range(8):
        a = math.tau * i / 8.0
        _add_radial_spoke(bm, a, 0.24, 0.50, 0.16, 0.20, 0.075, 0.07, mat_map["rim_spoke"])
        for split in (-0.16, 0.16):
            ca, sa = math.cos(a), math.sin(a)
            ca2, sa2 = math.cos(a + split), math.sin(a + split)
            p0 = Vector((0.20, 0.48 * ca, 0.48 * sa))
            p1 = Vector((0.25, 0.92 * ca2, 0.92 * sa2))
            dv = p1 - p0
            z_ax = dv.normalized()
            x_ax = Vector((1.0, 0.0, 0.0))
            y_ax = z_ax.cross(x_ax).normalized()
            x_ax = y_ax.cross(z_ax).normalized()
            _add_beveled_box(bm, (p0 + p1) * 0.5, Vector((0.06, 0.055, dv.length)),
                             Matrix((x_ax, y_ax, z_ax)).transposed().to_euler("XYZ"), 0.008, mat_map["rim_spoke"], 1)
    # Perimeter assembly bolts
    rot_x = Euler((0.0, math.radians(90.0), 0.0), "XYZ")
    for bi in range(16):
        ba = math.tau * bi / 16.0
        _add_lathe_ring(bm, Vector((0.0, 0.91 * math.cos(ba), 0.91 * math.sin(ba))), rot_x,
                        [(0.0, 0.30), (0.022, 0.30), (0.024, 0.25)], 6, mat_map["chrome"])
    _finalize_bm_obj(obj, mesh, bm)
    rims.append(obj)

    # 4. RIM_WATANABE_8SPOKE (Classic 8 rounded banana spokes)
    obj, mesh, bm = _new_bm_obj("RIM_WATANABE_8SPOKE", mats)
    _add_rim_barrel_and_brake(bm, mat_map, lip_depth=0.16)
    for i in range(8):
        a = math.tau * i / 8.0
        ca, sa = math.cos(a), math.sin(a)
        pts = [
            Vector((0.20, 0.25 * ca, 0.25 * sa)),
            Vector((0.30, 0.58 * ca, 0.58 * sa)),
            Vector((0.24, 0.93 * ca, 0.93 * sa)),
        ]
        _add_tube_path(bm, pts, [0.095, 0.085, 0.075], 8, mat_map["rim_spoke"], cap=True)
    _finalize_bm_obj(obj, mesh, bm)
    rims.append(obj)

    # 5. RIM_AERO_TURBINE (12 angled turbofan aero blades + aero shroud ring)
    obj, mesh, bm = _new_bm_obj("RIM_AERO_TURBINE", mats)
    _add_rim_barrel_and_brake(bm, mat_map, lip_depth=0.10)
    rot_x = Euler((0.0, math.radians(90.0), 0.0), "XYZ")
    _add_lathe_ring(bm, Vector((0.0, 0.0, 0.0)), rot_x,
                    [(0.65, 0.31), (0.95, 0.31), (0.95, 0.26), (0.65, 0.26)], 28, mat_map["rim_spoke"])
    for i in range(12):
        a = math.tau * i / 12.0
        _add_radial_spoke(bm, a, 0.25, 0.72, 0.18, 0.28, 0.07, 0.05, mat_map["rim_spoke"], tangent_off=0.06)
    _finalize_bm_obj(obj, mesh, bm)
    rims.append(obj)

    # 6. RIM_TRACK_10SPOKE (Razor-thin motorsport 10-spoke)
    obj, mesh, bm = _new_bm_obj("RIM_TRACK_10SPOKE", mats)
    _add_rim_barrel_and_brake(bm, mat_map, lip_depth=0.12)
    for i in range(10):
        _add_radial_spoke(bm, math.tau * i / 10.0, 0.24, 0.94, 0.16, 0.30, 0.068, 0.075, mat_map["rim_spoke"])
    _finalize_bm_obj(obj, mesh, bm)
    rims.append(obj)

    return rims


# ==============================================================================
# 3. Cabin Accessories, Switch Panels & Shift Knobs (Canonical Cockpit glTF Space)
# ==============================================================================

def build_cabin_accessories(mats, mat_map) -> list[bpy.types.Object]:
    objs = []

    # 1. ACC_MIRROR_CHARM (JDM Tsurikawa ring hanging beneath MirrorHousing (0, 1.22, -0.24))
    obj, mesh, bm = _new_bm_obj("ACC_MIRROR_CHARM", mats)
    _add_tube_path(bm, [g2b(0.0, 1.222, -0.240), g2b(0.0, 1.158, -0.240)], 0.0022, 6, mat_map["white_ivory"], cap=True)
    _add_beveled_box(bm, g2b(0.0, 1.162, -0.240), Vector((0.012, 0.008, 0.014)), None, 0.002, mat_map["anodized"], 1)
    # Tsurikawa ring loop
    ring_pts = [g2b(0.028 * math.cos(math.tau * i / 20), 1.124 + 0.028 * math.sin(math.tau * i / 20), -0.240)
                for i in range(20)]
    _add_tube_path(bm, ring_pts, 0.0055, 8, mat_map["racing_red"], closed_loop=True)
    _finalize_bm_obj(obj, mesh, bm)
    objs.append(obj)

    # 2. ACC_DASH_MASCOT (Stylized JDM mini GT racing helmet / lucky mascot on passenger dash (0.28, 0.788, -0.40))
    obj, mesh, bm = _new_bm_obj("ACC_DASH_MASCOT", mats)
    base_g = Vector((0.28, 0.788, -0.40))
    _add_lathe_ring(bm, g2b(*base_g), Euler((0.0, 0.0, 0.0), "XYZ"),
                    [(0.0, 0.0), (0.026, 0.0), (0.024, 0.006), (0.0, 0.006)], 16, mat_map["anodized"])
    # Spring neck + mini GT helmet shell + racing stripe + dark visor
    _add_tube_path(bm, [g2b(base_g.x, base_g.y + 0.005, base_g.z), g2b(base_g.x, base_g.y + 0.022, base_g.z)],
                   0.004, 8, mat_map["chrome"], cap=True)
    hc_bl = g2b(base_g.x, base_g.y + 0.048, base_g.z)
    _add_uv_sphere(bm, hc_bl, Vector((0.030, 0.032, 0.030)), mat_map["racing_red"], 16, 12)
    # White center helmet stripe & glossy dark visor facing driver
    _add_beveled_box(bm, hc_bl + Vector((0.0, 0.0, 0.002)), Vector((0.009, 0.056, 0.054)), None, 0.003, mat_map["white_ivory"], 2)
    _add_beveled_box(bm, hc_bl + Vector((-0.006, -0.024, 0.002)), Vector((0.038, 0.015, 0.017)),
                     Euler((0.0, 0.0, 0.30), "XYZ"), 0.004, mat_map["dial_dark"], 2)
    _finalize_bm_obj(obj, mesh, bm)
    objs.append(obj)

    # 3. ACC_BOOST_POD (Left dash triple aux boost/oil/AFR gauge pod at (-0.58, 0.784, -0.42), zero sightline block!)
    obj, mesh, bm = _new_bm_obj("ACC_BOOST_POD", mats)
    pod_base = Vector((-0.58, 0.784, -0.42))
    _add_beveled_box(bm, g2b(*pod_base) + Vector((0.0, 0.0, 0.006)), Vector((0.145, 0.048, 0.012)),
                     Euler((0.0, 0.0, -0.22), "XYZ"), 0.004, mat_map["carbon"], 2)
    for gi in range(3):
        gx = pod_base.x + (gi - 1) * 0.044
        gz = pod_base.z + (gi - 1) * 0.010
        gc_bl = g2b(gx, pod_base.y + 0.026, gz)
        rot_p = Euler((math.radians(-90.0) - 0.16, 0.0, -0.24), "XYZ")
        _add_lathe_ring(bm, gc_bl, rot_p,
                        [(0.016, 0.022), (0.017, -0.004), (0.021, -0.005), (0.022, 0.022)], 16, mat_map["carbon"])
        _add_lathe_ring(bm, gc_bl, rot_p,
                        [(0.0, 0.006), (0.016, 0.006), (0.016, 0.008), (0.0, 0.008)], 14, mat_map["dial_dark"])
        _add_beveled_box(bm, gc_bl + rot_p.to_matrix() @ Vector((0.004, 0.004, 0.004)),
                         Vector((0.0018, 0.011, 0.0015)), rot_p, 0.0003, mat_map["emit_cyan"], 1)
    _finalize_bm_obj(obj, mesh, bm)
    objs.append(obj)

    # 4. ACC_TURBO_TIMER (Compact JDM digital turbo timer beside right wheel edge (-0.16, 0.768, -0.35))
    obj, mesh, bm = _new_bm_obj("ACC_TURBO_TIMER", mats)
    tt_rot = Euler((-0.25, 0.0, 0.16), "XYZ")
    tt_c = g2b(-0.155, 0.768, -0.352)
    _add_beveled_box(bm, tt_c, Vector((0.056, 0.032, 0.018)), tt_rot, 0.003, mat_map["anodized"], 2)
    _add_beveled_box(bm, tt_c + tt_rot.to_matrix() @ Vector((-0.006, -0.0155, 0.0)),
                     Vector((0.034, 0.003, 0.011)), tt_rot, 0.0005, mat_map["emit_red"], 1)
    for bi in range(2):
        _add_beveled_box(bm, tt_c + tt_rot.to_matrix() @ Vector((0.018, -0.016, (bi - 0.5) * 0.007)),
                         Vector((0.006, 0.003, 0.004)), tt_rot, 0.0005, mat_map["aluminum"], 1)
    _finalize_bm_obj(obj, mesh, bm)
    objs.append(obj)

    # 5-7. Switch Panels (Aligned cleanly over center stack plate (-0.020, 0.625, -0.332), deep enough to enclose stock knobs!)
    plate_c_bl = g2b(-0.020, 0.625, -0.332)
    plate_rot = Euler((-0.44, 0.0, 0.18), "XYZ")
    pm = plate_rot.to_matrix()
    plate_box_bl = plate_c_bl + pm @ Vector((0.0, -0.013, 0.0))
    plate_front_bl = plate_c_bl + pm @ Vector((0.0, -0.021, 0.0))

    # 5. SWITCH_CARBON_TOGGLE (Carbon motorsport plate + glowing red ENGINE START button + 4 toggles)
    obj, mesh, bm = _new_bm_obj("SWITCH_CARBON_TOGGLE", mats)
    _add_beveled_box(bm, plate_box_bl, Vector((0.188, 0.024, 0.094)), plate_rot, 0.003, mat_map["carbon"], 2)
    rot_s = Euler((math.radians(-90.0) - 0.44, 0.0, 0.18), "XYZ")
    _add_lathe_ring(bm, plate_front_bl + pm @ Vector((-0.055, -0.004, 0.0)), rot_s,
                    [(0.0, -0.010), (0.016, -0.010), (0.019, -0.002), (0.020, 0.0)], 16, mat_map["emit_red"])
    for ti in range(4):
        tc = plate_front_bl + pm @ Vector((-0.005 + ti * 0.026, -0.005, 0.012))
        _add_beveled_box(bm, tc, Vector((0.012, 0.008, 0.016)), plate_rot, 0.001, mat_map["anodized"], 1)
        _add_tube_path(bm, [tc, tc + pm @ Vector((0.0, -0.016, 0.005))], 0.0025, 6, mat_map["chrome"], cap=True)
    _finalize_bm_obj(obj, mesh, bm)
    objs.append(obj)

    # 6. SWITCH_RALLY_BREAKER (Brushed aluminum plate + chrome toggles + yellow safety guards)
    obj, mesh, bm = _new_bm_obj("SWITCH_RALLY_BREAKER", mats)
    _add_beveled_box(bm, plate_box_bl, Vector((0.188, 0.024, 0.094)), plate_rot, 0.003, mat_map["aluminum"], 2)
    for ti in range(4):
        tc = plate_front_bl + pm @ Vector((-0.060 + ti * 0.040, -0.005, 0.004))
        _add_beveled_box(bm, tc, Vector((0.018, 0.016, 0.024)), plate_rot, 0.002, mat_map["rally_yellow"], 1)
        _add_tube_path(bm, [tc, tc + pm @ Vector((0.0, -0.016, 0.006))], 0.0028, 6, mat_map["chrome"], cap=True)
        _add_beveled_box(bm, plate_front_bl + pm @ Vector((-0.060 + ti * 0.040, -0.005, 0.028)),
                         Vector((0.006, 0.004, 0.006)), plate_rot, 0.001, mat_map["emit_amber"], 1)
    _finalize_bm_obj(obj, mesh, bm)
    objs.append(obj)

    # 7. SWITCH_NEON_CYBER (Dark anodized switchbank with glowing cyan & magenta rocker bars)
    obj, mesh, bm = _new_bm_obj("SWITCH_NEON_CYBER", mats)
    _add_beveled_box(bm, plate_box_bl, Vector((0.188, 0.024, 0.094)), plate_rot, 0.003, mat_map["anodized"], 2)
    for ri in range(5):
        rm = "emit_cyan" if (ri % 2 == 0) else "emit_magenta"
        rc = plate_front_bl + pm @ Vector((-0.064 + ri * 0.032, -0.006, 0.0))
        _add_beveled_box(bm, rc, Vector((0.020, 0.008, 0.042)), plate_rot, 0.002, mat_map[rm], 1)
    _finalize_bm_obj(obj, mesh, bm)
    objs.append(obj)

    # 8-10. Shift Knobs (Positioned at shifter shaft tip (-0.015, 0.582, -0.185) in glTF)
    knob_base = g2b(-0.015, 0.582, -0.185)
    knob_tilt = Euler((0.08, 0.0, 0.0), "XYZ")

    # 8. KNOB_TITANIUM_BALL (Burnt-blue titanium sphere + red H-pattern cap)
    obj, mesh, bm = _new_bm_obj("KNOB_TITANIUM_BALL", mats)
    _add_lathe_ring(bm, knob_base, knob_tilt,
                    [(0.008, 0.0), (0.012, 0.012), (0.010, 0.018)], 14, mat_map["chrome"])
    _add_uv_sphere(bm, knob_base + Vector((0.0, 0.0, 0.038)), Vector((0.027, 0.027, 0.027)), mat_map["burnt_ti"], 18, 14)
    _add_lathe_ring(bm, knob_base + Vector((0.0, 0.0, 0.062)), knob_tilt,
                    [(0.0, 0.004), (0.012, 0.004), (0.013, 0.0)], 14, mat_map["racing_red"])
    _finalize_bm_obj(obj, mesh, bm)
    objs.append(obj)

    # 9. KNOB_KATANA_HILT (JDM drift katana tsuka + gold tsuba + red diamond wrap)
    obj, mesh, bm = _new_bm_obj("KNOB_KATANA_HILT", mats)
    # Gold tsuba guard
    _add_lathe_ring(bm, knob_base + Vector((0.0, 0.0, 0.012)), knob_tilt,
                    [(0.010, -0.004), (0.034, -0.004), (0.034, 0.004), (0.010, 0.004)], 18, mat_map["gold_brass"])
    # Wrapped katana handle (0.14m tall)
    _add_beveled_box(bm, knob_base + Vector((0.0, 0.0, 0.084)), Vector((0.024, 0.032, 0.140)),
                     knob_tilt, 0.006, mat_map["anodized"], 2)
    for wi in range(5):
        _add_beveled_box(bm, knob_base + Vector((0.0, 0.0, 0.032 + wi * 0.024)),
                         Vector((0.026, 0.034, 0.010)), knob_tilt, 0.002, mat_map["racing_red"], 1)
    # Gold pommel kashira
    _add_beveled_box(bm, knob_base + Vector((0.0, 0.0, 0.156)), Vector((0.025, 0.033, 0.014)),
                     knob_tilt, 0.004, mat_map["gold_brass"], 2)
    _finalize_bm_obj(obj, mesh, bm)
    objs.append(obj)

    # 10. KNOB_CARBON_PISTOL (Motorsport carbon pistol grip + red thumb button)
    obj, mesh, bm = _new_bm_obj("KNOB_CARBON_PISTOL", mats)
    _add_lathe_ring(bm, knob_base, knob_tilt, [(0.009, 0.0), (0.013, 0.022), (0.011, 0.028)], 14, mat_map["anodized"])
    _add_beveled_box(bm, knob_base + Vector((0.0, -0.004, 0.062)), Vector((0.026, 0.038, 0.082)),
                     Euler((0.18, 0.0, 0.0), "XYZ"), 0.008, mat_map["carbon"], 2)
    _add_beveled_box(bm, knob_base + Vector((0.0, 0.010, 0.095)), Vector((0.028, 0.052, 0.024)),
                     Euler((-0.15, 0.0, 0.0), "XYZ"), 0.007, mat_map["carbon"], 2)
    _add_beveled_box(bm, knob_base + Vector((-0.012, -0.010, 0.090)), Vector((0.008, 0.012, 0.014)),
                     None, 0.002, mat_map["racing_red"], 1)
    _finalize_bm_obj(obj, mesh, bm)
    objs.append(obj)

    return objs


# ==============================================================================
# 4. Twenty Viral Hanging Mirror Charms (CHARM_01 .. CHARM_20)
#    CRITICAL PIVOT RULE: Local origin (0,0,0) = top cord attachment point;
#    hangs downward along glTF -Y (y in [-0.125, 0.0], width <= 0.070m).
# ==============================================================================

def _add_charm_cord(bm: bmesh.types.BMesh, y_bot: float, mat_idx: int,
                    clasp_mat: int | None = None, r: float = 0.0018):
    """Hanging cord starting strictly at (0,0,0) down to y_bot in glTF space."""
    _add_tube_path(bm, [g2b(0.0, 0.0, 0.0), g2b(0.0, y_bot, 0.0)], r, 6, mat_idx, cap=True)
    if clasp_mat is not None:
        _add_beveled_box(bm, g2b(0.0, y_bot - 0.003, 0.0), Vector((0.010, 0.007, 0.010)),
                         None, 0.0015, clasp_mat, 1)


def build_viral_charms(mats, mat_map) -> list[bpy.types.Object]:
    charms = []

    # 01: RedTsurikawa — Classic crimson subway ring + black woven strap + clasp
    obj, mesh, bm = _new_bm_obj("CHARM_01", mats)
    _add_beveled_box(bm, g2b(0.0, -0.026, 0.0), Vector((0.009, 0.003, 0.052)), None, 0.001, mat_map["leather"], 1)
    _add_beveled_box(bm, g2b(0.0, -0.054, 0.0), Vector((0.013, 0.008, 0.010)), None, 0.0015, mat_map["chrome"], 1)
    pts = [g2b(0.025 * math.cos(math.tau * i / 20), -0.086 + 0.025 * math.sin(math.tau * i / 20), 0.0)
           for i in range(20)]
    _add_tube_path(bm, pts, 0.0052, 8, mat_map["racing_red"], closed_loop=True)
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    # 02: HeartTsurikawa — Pink 3D heart tsurikawa ring + black strap + chrome clasp
    obj, mesh, bm = _new_bm_obj("CHARM_02", mats)
    _add_beveled_box(bm, g2b(0.0, -0.024, 0.0), Vector((0.009, 0.003, 0.048)), None, 0.001, mat_map["leather"], 1)
    _add_beveled_box(bm, g2b(0.0, -0.050, 0.0), Vector((0.013, 0.008, 0.010)), None, 0.0015, mat_map["chrome"], 1)
    h_pts = []
    for i in range(24):
        t = math.tau * i / 24.0
        hx = 0.00165 * (16.0 * (math.sin(t) ** 3))
        hy = 0.00165 * (13.0 * math.cos(t) - 5.0 * math.cos(2 * t) - 2.0 * math.cos(3 * t) - math.cos(4 * t))
        h_pts.append(g2b(hx, -0.084 + hy, 0.0))
    _add_tube_path(bm, h_pts, 0.0046, 8, mat_map["hot_pink"], closed_loop=True)
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    # 03: StarTsurikawa — Rally yellow 5-point star ring + black strap + clasp
    obj, mesh, bm = _new_bm_obj("CHARM_03", mats)
    _add_beveled_box(bm, g2b(0.0, -0.024, 0.0), Vector((0.009, 0.003, 0.048)), None, 0.001, mat_map["leather"], 1)
    _add_beveled_box(bm, g2b(0.0, -0.050, 0.0), Vector((0.013, 0.008, 0.010)), None, 0.0015, mat_map["anodized"], 1)
    s_pts = []
    for i in range(10):
        ang = math.pi * 0.5 + math.tau * i / 10.0
        sr = 0.028 if (i % 2 == 0) else 0.0135
        s_pts.append(g2b(sr * math.cos(ang), -0.084 + sr * math.sin(ang), 0.0))
    _add_tube_path(bm, s_pts, 0.0042, 6, mat_map["rally_yellow"], closed_loop=True)
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    # 04 & 05: Helper for Fuzzy Dice Pair (White & Red)
    def _make_dice(name: str, body_mat: str, pip_mat: str):
        d_obj, d_mesh, dbm = _new_bm_obj(name, mats)
        for sx, dy, dz, rot_z in [(-0.014, -0.072, 0.004, 0.25), (0.014, -0.092, -0.004, -0.32)]:
            dc = g2b(sx, dy, dz)
            _add_tube_path(dbm, [g2b(0.0, 0.0, 0.0), dc + Vector((0.0, 0.0, 0.010))], 0.0014, 5, mat_map["white_ivory"])
            d_rot = Euler((0.18, 0.22, rot_z), "XYZ")
            _add_beveled_box(dbm, dc, Vector((0.025, 0.025, 0.025)), d_rot, 0.004, mat_map[body_mat], 2)
            # Front pips (5-pip pattern on front -Y face in Blender)
            rm = d_rot.to_matrix()
            for px, pz in [(0.0, 0.0), (-0.006, -0.006), (0.006, -0.006), (-0.006, 0.006), (0.006, 0.006)]:
                _add_uv_sphere(dbm, dc + rm @ Vector((px, -0.0128, pz)), Vector((0.0022, 0.0012, 0.0022)),
                               mat_map[pip_mat], 6, 4)
        _finalize_bm_obj(d_obj, d_mesh, dbm)
        return d_obj

    charms.append(_make_dice("CHARM_04", "white_ivory", "gloss_black"))
    charms.append(_make_dice("CHARM_05", "racing_red", "white_ivory"))

    # 06 & 07: Helper for Pine Tree Air Fresheners (Green & Black Ice)
    def _make_tree(name: str, tree_mat: str, band_mat: str):
        t_obj, t_mesh, tbm = _new_bm_obj(name, mats)
        _add_charm_cord(tbm, -0.036, mat_map["white_ivory"], r=0.0012)
        # 3 classic pine tiers + trunk
        tiers = [(-0.048, 0.026, 0.022), (-0.068, 0.040, 0.026), (-0.090, 0.052, 0.028)]
        for ty, tw, th in tiers:
            # Tapered triangle-prism via loft
            grid = [
                [g2b(-tw * 0.14, ty + th * 0.5, -0.0025), g2b(tw * 0.14, ty + th * 0.5, -0.0025),
                 g2b(tw * 0.14, ty + th * 0.5, 0.0025), g2b(-tw * 0.14, ty + th * 0.5, 0.0025)],
                [g2b(-tw * 0.50, ty - th * 0.5, -0.0025), g2b(tw * 0.50, ty - th * 0.5, -0.0025),
                 g2b(tw * 0.50, ty - th * 0.5, 0.0025), g2b(-tw * 0.50, ty - th * 0.5, 0.0025)],
            ]
            _add_loft_grid(tbm, grid, mat_map[tree_mat], closed_u=False, closed_v=True, cap_ends=True)
        _add_beveled_box(tbm, g2b(0.0, -0.107, 0.0), Vector((0.016, 0.0055, 0.009)), None, 0.001, mat_map[band_mat], 1)
        _add_beveled_box(tbm, g2b(0.0, -0.114, 0.0), Vector((0.012, 0.005, 0.010)), None, 0.001, mat_map[tree_mat], 1)
        _finalize_bm_obj(t_obj, t_mesh, tbm)
        return t_obj

    charms.append(_make_tree("CHARM_06", "pine_green", "white_ivory"))
    charms.append(_make_tree("CHARM_07", "gloss_black", "emit_cyan"))

    # 08: GoldenManekiNeko — Lucky gold beckoning cat + red collar + raised paw
    obj, mesh, bm = _new_bm_obj("CHARM_08", mats)
    _add_charm_cord(bm, -0.044, mat_map["racing_red"], mat_map["gold_brass"])
    _add_uv_sphere(bm, g2b(0.0, -0.064, 0.0), Vector((0.018, 0.016, 0.016)), mat_map["gold_brass"], 12, 10)
    _add_uv_sphere(bm, g2b(0.0, -0.094, 0.0), Vector((0.021, 0.018, 0.022)), mat_map["gold_brass"], 12, 10)
    # Pointed cat ears + red collar + gold bell + beckoning left paw + dark eyes
    for sx in (-1.0, 1.0):
        _add_beveled_box(bm, g2b(sx * 0.011, -0.048, 0.0), Vector((0.008, 0.006, 0.012)),
                         Euler((0.0, sx * -0.25, 0.0), "XYZ"), 0.002, mat_map["gold_brass"], 1)
        _add_uv_sphere(bm, g2b(sx * 0.0065, -0.062, 0.015), Vector((0.0025, 0.0015, 0.0025)), mat_map["gloss_black"], 6, 5)
    _add_lathe_ring(bm, g2b(0.0, -0.077, 0.0), Euler((0.0, 0.0, 0.0), "XYZ"),
                    [(0.012, -0.002), (0.016, -0.002), (0.016, 0.002), (0.012, 0.002)], 12, mat_map["racing_red"])
    _add_uv_sphere(bm, g2b(0.0, -0.079, 0.016), Vector((0.004, 0.004, 0.004)), mat_map["gold_brass"], 8, 6)
    _add_tube_path(bm, [g2b(-0.018, -0.086, 0.006), g2b(-0.022, -0.062, 0.012)], [0.0055, 0.0050], 7, mat_map["gold_brass"])
    _add_beveled_box(bm, g2b(0.0, -0.096, 0.017), Vector((0.014, 0.003, 0.020)), None, 0.002, mat_map["white_ivory"], 1)
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    # 09: RedDaruma — Round crimson Japanese Daruma doll + ivory face + bold brows + gold stripes
    obj, mesh, bm = _new_bm_obj("CHARM_09", mats)
    _add_charm_cord(bm, -0.048, mat_map["gold_brass"], mat_map["gold_brass"])
    _add_uv_sphere(bm, g2b(0.0, -0.084, 0.0), Vector((0.025, 0.024, 0.029)), mat_map["racing_red"], 14, 12)
    _add_uv_sphere(bm, g2b(0.0, -0.075, 0.016), Vector((0.017, 0.010, 0.012)), mat_map["white_ivory"], 10, 8)
    for sx in (-1.0, 1.0):
        _add_uv_sphere(bm, g2b(sx * 0.0065, -0.075, 0.025), Vector((0.0035, 0.0015, 0.0035)), mat_map["gloss_black"], 6, 5)
        _add_beveled_box(bm, g2b(sx * 0.007, -0.069, 0.025), Vector((0.008, 0.002, 0.0025)),
                         Euler((0.0, sx * 0.25, 0.0), "XYZ"), 0.0005, mat_map["gloss_black"], 1)
    _add_beveled_box(bm, g2b(0.0, -0.098, 0.022), Vector((0.016, 0.003, 0.012)), None, 0.001, mat_map["gold_brass"], 1)
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    # 10: OmamoriAmulet — Woven crimson & gold silk lucky amulet pouch + knot bow
    obj, mesh, bm = _new_bm_obj("CHARM_10", mats)
    _add_charm_cord(bm, -0.046, mat_map["gold_brass"])
    # Pentagonal brocade pouch
    p_grid = [
        [g2b(-0.012, -0.048, -0.006), g2b(0.012, -0.048, -0.006), g2b(0.012, -0.048, 0.006), g2b(-0.012, -0.048, 0.006)],
        [g2b(-0.021, -0.060, -0.007), g2b(0.021, -0.060, -0.007), g2b(0.021, -0.060, 0.007), g2b(-0.021, -0.060, 0.007)],
        [g2b(-0.021, -0.108, -0.007), g2b(0.021, -0.108, -0.007), g2b(0.021, -0.108, 0.007), g2b(-0.021, -0.108, 0.007)],
    ]
    _add_loft_grid(bm, p_grid, mat_map["racing_red"], closed_u=False, closed_v=True, cap_ends=True)
    # Gold center emblem strip & knot bow
    _add_beveled_box(bm, g2b(0.0, -0.084, 0.0), Vector((0.011, 0.0155, 0.036)), None, 0.001, mat_map["gold_brass"], 1)
    for sx in (-1.0, 1.0):
        _add_beveled_box(bm, g2b(sx * 0.009, -0.055, 0.008), Vector((0.012, 0.003, 0.005)),
                         Euler((0.0, sx * -0.4, 0.0), "XYZ"), 0.001, mat_map["white_ivory"], 1)
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    # 11: MiniTurbo — Chrome JDM snail turbocharger + blue turbine inlet + gold CHRA
    obj, mesh, bm = _new_bm_obj("CHARM_11", mats)
    _add_charm_cord(bm, -0.050, mat_map["anodized"], mat_map["chrome"])
    rot_f = Euler((math.radians(-90.0), 0.0, 0.0), "XYZ")
    # Spiral snail volute ring
    snail_pts = []
    for i in range(18):
        ang = math.tau * i / 16.0
        sr = 0.016 + 0.004 * (i / 18.0)
        snail_pts.append(g2b(sr * math.cos(ang), -0.084 + sr * math.sin(ang), 0.005))
    _add_tube_path(bm, snail_pts, [0.0065 + 0.0035 * (i / 18.0) for i in range(18)], 8, mat_map["chrome"], cap=True)
    # Compressor inlet bellmouth + turbine rear housing
    _add_lathe_ring(bm, g2b(0.0, -0.084, 0.008), rot_f,
                    [(0.005, 0.006), (0.014, -0.008), (0.016, -0.006), (0.012, 0.008)], 14, mat_map["nos_blue"])
    _add_lathe_ring(bm, g2b(0.0, -0.084, -0.006), rot_f,
                    [(0.0, 0.016), (0.017, 0.016), (0.017, 0.002), (0.0, 0.002)], 14, mat_map["gold_brass"])
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    # 12: NosBottle — Metallic electric-blue NOS bottle + brass valve + label band
    obj, mesh, bm = _new_bm_obj("CHARM_12", mats)
    _add_charm_cord(bm, -0.042, mat_map["anodized"])
    # Brass top valve + gauge
    _add_lathe_ring(bm, g2b(0.0, -0.054, 0.0), Euler((0.0, 0.0, 0.0), "XYZ"),
                    [(0.0, 0.012), (0.005, 0.012), (0.005, 0.0), (0.008, -0.004)], 10, mat_map["gold_brass"])
    _add_beveled_box(bm, g2b(0.008, -0.048, 0.0), Vector((0.010, 0.006, 0.006)), None, 0.001, mat_map["chrome"], 1)
    # Blue cylinder bottle body (y = -0.058 down to -0.118)
    b_prof = [
        (0.0, -0.060), (0.014, -0.060), (0.0155, -0.055),
        (0.0155, -0.014), (0.012, -0.005), (0.006, 0.0), (0.0, 0.0),
    ]
    _add_lathe_ring(bm, g2b(0.0, -0.056, 0.0), Euler((0.0, 0.0, 0.0), "XYZ"), b_prof, 16, mat_map["nos_blue"])
    # Yellow/orange NOS label band around midsection
    _add_lathe_ring(bm, g2b(0.0, -0.086, 0.0), Euler((0.0, 0.0, 0.0), "XYZ"),
                    [(0.0158, -0.010), (0.0158, 0.010), (0.0145, 0.010)], 16, mat_map["rally_yellow"])
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    # 13: MiniTe37Rim — Miniature 6-spoke Bronze TE37 wheel + tire + brake disc
    obj, mesh, bm = _new_bm_obj("CHARM_13", mats)
    _add_charm_cord(bm, -0.054, mat_map["leather"], mat_map["chrome"])
    wc = g2b(0.0, -0.086, 0.0)
    rot_f = Euler((math.radians(-90.0), 0.0, 0.0), "XYZ")
    # Rubber tire + bronze stepped lip + brake rotor
    _add_lathe_ring(bm, wc, rot_f,
                    [(0.022, -0.009), (0.029, -0.008), (0.029, 0.008), (0.022, 0.009)], 18, mat_map["leather"])
    _add_lathe_ring(bm, wc, rot_f,
                    [(0.019, -0.009), (0.0225, -0.0095), (0.0225, 0.0095), (0.019, 0.009)], 18, mat_map["bronze_te37"])
    _add_lathe_ring(bm, wc, rot_f,
                    [(0.005, 0.002), (0.016, 0.002), (0.016, 0.005)], 14, mat_map["chrome"])
    for si in range(6):
        sa = math.tau * si / 6.0
        sp = wc + Vector((0.0125 * math.cos(sa), -0.005, 0.0125 * math.sin(sa)))
        _add_beveled_box(bm, sp, Vector((0.0045, 0.004, 0.016)),
                         Euler((0.0, sa, 0.0), "XYZ"), 0.0008, mat_map["bronze_te37"], 1)
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    # 14: BoxingGloves — Twin red mini boxing gloves + white laced wrist cuffs
    obj, mesh, bm = _new_bm_obj("CHARM_14", mats)
    for sx, gy, gz, tilt in [(-0.013, -0.082, 0.003, 0.25), (0.013, -0.090, -0.003, -0.28)]:
        gc = g2b(sx, gy, gz)
        _add_tube_path(bm, [g2b(0.0, 0.0, 0.0), gc + Vector((0.0, 0.0, 0.016))], 0.0013, 5, mat_map["white_ivory"])
        g_rot = Euler((0.12, tilt, 0.0), "XYZ")
        gm = g_rot.to_matrix()
        # Wrist cuff (white + red)
        _add_beveled_box(bm, gc + gm @ Vector((0.0, 0.0, 0.013)), Vector((0.014, 0.013, 0.012)),
                         g_rot, 0.003, mat_map["white_ivory"], 1)
        # Padded fist + thumb
        _add_uv_sphere(bm, gc + gm @ Vector((0.0, 0.0, -0.004)), Vector((0.012, 0.011, 0.014)),
                       mat_map["racing_red"], 10, 8)
        _add_uv_sphere(bm, gc + gm @ Vector((-sx * 0.55, -0.007, 0.0)), Vector((0.0055, 0.005, 0.008)),
                       mat_map["racing_red"], 8, 6)
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    # 15: EightBall — Glossy black #8 billiard ball + white circle + 8 emblem
    obj, mesh, bm = _new_bm_obj("CHARM_15", mats)
    _add_charm_cord(bm, -0.056, mat_map["anodized"], mat_map["chrome"])
    bc = g2b(0.0, -0.082, 0.0)
    _add_uv_sphere(bm, bc, Vector((0.025, 0.025, 0.025)), mat_map["gloss_black"], 16, 12)
    rot_f = Euler((math.radians(-90.0), 0.0, 0.0), "XYZ")
    _add_lathe_ring(bm, g2b(0.0, -0.082, 0.0242), rot_f,
                    [(0.0, -0.0015), (0.011, -0.0015), (0.0115, 0.001)], 14, mat_map["white_ivory"])
    for dy in (-0.0032, 0.0032):
        _add_lathe_ring(bm, g2b(0.0, -0.082 + dy, 0.0256), rot_f,
                        [(0.0018, -0.001), (0.0042, -0.001), (0.0042, 0.0005)], 10, mat_map["gloss_black"])
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    # 16: DiscoBall — Faceted mirror-chrome disco ball (flat-shaded facets!)
    obj, mesh, bm = _new_bm_obj("CHARM_16", mats)
    _add_charm_cord(bm, -0.055, mat_map["chrome"], mat_map["chrome"])
    _add_uv_sphere(bm, g2b(0.0, -0.082, 0.0), Vector((0.026, 0.026, 0.026)), mat_map["disco_mirror"], 14, 10)
    _finalize_bm_obj(obj, mesh, bm, smooth_angle_deg=4.0)  # Crisp mirror facets!
    charms.append(obj)

    # 17: RacerDuck — Yellow rubber duck wearing red/white GT racing helmet + visor
    obj, mesh, bm = _new_bm_obj("CHARM_17", mats)
    _add_charm_cord(bm, -0.045, mat_map["leather"], mat_map["gold_brass"])
    # Plump yellow duck body + upturned tail + head + orange beak
    _add_uv_sphere(bm, g2b(0.0, -0.092, -0.002), Vector((0.019, 0.023, 0.016)), mat_map["duck_yellow"], 12, 10)
    _add_beveled_box(bm, g2b(0.0, -0.085, -0.022), Vector((0.012, 0.012, 0.010)),
                     Euler((-0.45, 0.0, 0.0), "XYZ"), 0.003, mat_map["duck_yellow"], 1)
    _add_uv_sphere(bm, g2b(0.0, -0.066, 0.006), Vector((0.0145, 0.0145, 0.014)), mat_map["duck_yellow"], 12, 10)
    _add_beveled_box(bm, g2b(0.0, -0.069, 0.021), Vector((0.013, 0.010, 0.006)), None, 0.0025, mat_map["duck_orange"], 1)
    # Red GT racing helmet cap + white center stripe + dark visor
    _add_uv_sphere(bm, g2b(0.0, -0.061, 0.005), Vector((0.016, 0.016, 0.013)), mat_map["racing_red"], 12, 8)
    _add_beveled_box(bm, g2b(0.0, -0.054, 0.005), Vector((0.005, 0.028, 0.014)), None, 0.0015, mat_map["white_ivory"], 1)
    _add_beveled_box(bm, g2b(0.0, -0.062, 0.019), Vector((0.020, 0.006, 0.007)), None, 0.002, mat_map["gloss_black"], 1)
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    # 18: CyberGhost — Glowing cyan arcade/JDM ghost buddy + wavy skirt + dark eyes
    obj, mesh, bm = _new_bm_obj("CHARM_18", mats)
    _add_charm_cord(bm, -0.048, mat_map["anodized"])
    # Scalloped ghost body loft
    g_rings = []
    for ir, (gy, gr, wave_amp) in enumerate([
        (-0.050, 0.002, 0.0), (-0.056, 0.015, 0.0), (-0.068, 0.021, 0.0),
        (-0.086, 0.022, 0.0), (-0.104, 0.023, 0.005),
    ]):
        ring = []
        for s in range(16):
            a = math.tau * s / 16.0
            wy = math.sin(a * 4.0) * wave_amp
            ring.append(g2b(gr * math.cos(a), gy + wy, gr * math.sin(a)))
        g_rings.append(ring)
    _add_loft_grid(bm, g_rings, mat_map["emit_cyan"], closed_u=False, closed_v=True, cap_ends=True)
    for sx in (-1.0, 1.0):
        _add_uv_sphere(bm, g2b(sx * 0.007, -0.072, 0.020), Vector((0.004, 0.002, 0.005)), mat_map["gloss_black"], 8, 6)
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    # 19: ShibaInu — Cute Shiba Inu dog charm (tan coat + cream cheeks + pointy ears + red collar)
    obj, mesh, bm = _new_bm_obj("CHARM_19", mats)
    _add_charm_cord(bm, -0.046, mat_map["racing_red"], mat_map["gold_brass"])
    # Head + muzzle + cream cheeks + body
    _add_uv_sphere(bm, g2b(0.0, -0.066, 0.002), Vector((0.019, 0.018, 0.017)), mat_map["shiba_tan"], 12, 10)
    _add_uv_sphere(bm, g2b(0.0, -0.070, 0.017), Vector((0.011, 0.009, 0.009)), mat_map["white_ivory"], 10, 8)
    _add_uv_sphere(bm, g2b(0.0, -0.067, 0.025), Vector((0.003, 0.0025, 0.0025)), mat_map["gloss_black"], 6, 5)
    for sx in (-1.0, 1.0):
        _add_beveled_box(bm, g2b(sx * 0.012, -0.049, 0.0), Vector((0.009, 0.006, 0.013)),
                         Euler((0.0, sx * -0.22, 0.0), "XYZ"), 0.002, mat_map["shiba_tan"], 1)
        _add_uv_sphere(bm, g2b(sx * 0.007, -0.063, 0.017), Vector((0.0026, 0.0015, 0.0026)), mat_map["gloss_black"], 6, 5)
    _add_lathe_ring(bm, g2b(0.0, -0.081, 0.001), Euler((0.0, 0.0, 0.0), "XYZ"),
                    [(0.011, -0.002), (0.015, -0.002), (0.015, 0.002), (0.011, 0.002)], 12, mat_map["racing_red"])
    _add_uv_sphere(bm, g2b(0.0, -0.096, 0.0), Vector((0.016, 0.016, 0.018)), mat_map["shiba_tan"], 10, 8)
    _add_beveled_box(bm, g2b(0.0, -0.095, 0.014), Vector((0.012, 0.004, 0.016)), None, 0.002, mat_map["white_ivory"], 1)
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    # 20: KoiTassel — Ornate gold knot + sculpted crimson/gold koi fish + flowing silk tassel
    obj, mesh, bm = _new_bm_obj("CHARM_20", mats)
    _add_charm_cord(bm, -0.038, mat_map["gold_brass"])
    _add_beveled_box(bm, g2b(0.0, -0.041, 0.0), Vector((0.014, 0.006, 0.012)),
                     Euler((0.0, math.radians(45.0), 0.0), "XYZ"), 0.002, mat_map["gold_brass"], 1)
    # Curved S-shaped koi body + pectoral fins + forked tail
    koi_pts = [
        g2b(0.002, -0.052, 0.002),
        g2b(-0.004, -0.064, 0.004),
        g2b(0.004, -0.078, 0.001),
        g2b(-0.002, -0.090, -0.002),
    ]
    _add_tube_path(bm, koi_pts, [0.0075, 0.0115, 0.0085, 0.0035], 10, mat_map["racing_red"], cap=True)
    for sx in (-1.0, 1.0):
        _add_beveled_box(bm, g2b(sx * 0.012, -0.065, 0.003), Vector((0.012, 0.002, 0.008)),
                         Euler((0.2, sx * 0.4, 0.0), "XYZ"), 0.0008, mat_map["gold_brass"], 1)
        _add_beveled_box(bm, g2b(sx * 0.006, -0.094, -0.002), Vector((0.010, 0.002, 0.010)),
                         Euler((0.0, sx * -0.45, 0.0), "XYZ"), 0.0008, mat_map["gold_brass"], 1)
    # Crimson & gold silk tassel below koi (-0.098 down to -0.121)
    _add_lathe_ring(bm, g2b(0.0, -0.100, 0.0), Euler((0.0, 0.0, 0.0), "XYZ"),
                    [(0.0, 0.0), (0.005, 0.0), (0.009, -0.021), (0.0, -0.021)], 12, mat_map["racing_red"])
    _finalize_bm_obj(obj, mesh, bm)
    charms.append(obj)

    return charms


# ==============================================================================
# Export & glTF 2.0 Verification
# ==============================================================================

def export_custom_parts_glb(glb_out: Path, objs: list[bpy.types.Object]) -> int:
    glb_out.parent.mkdir(parents=True, exist_ok=True)
    bpy.ops.object.select_all(action="DESELECT")
    for o in objs:
        o.select_set(True)
    bpy.context.view_layer.objects.active = objs[0]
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
    )
    size_bytes = glb_out.stat().st_size
    print(f"[EXPORT] Wrote {glb_out} ({size_bytes:,} bytes / {size_bytes / (1024*1024):.2f} MB)")
    assert size_bytes <= 4_000_000, f"GLB {size_bytes} exceeds 4.0 MB limit!"
    return size_bytes


def verify_custom_parts_glb(glb_path: Path):
    data = glb_path.read_bytes()
    magic, version, _ = struct.unpack_from("<III", data, 0)
    assert magic == 0x46546C67 and version == 2
    chunk_len, chunk_type = struct.unpack_from("<II", data, 12)
    assert chunk_type == 0x4E4F534A
    gltf = json.loads(data[20 : 20 + chunk_len].decode("utf-8"))

    accessors = gltf["accessors"]
    nodes = gltf.get("nodes", [])
    total_tris = 0
    charm_tris = 0
    charm_names = set()
    print(f"[GLB VERIFY] {len(nodes)} nodes, {len(gltf.get('materials', []))} materials")
    for node in nodes:
        name = node.get("name", "?")
        mesh = gltf["meshes"][node["mesh"]]
        mn, mx = [1e9] * 3, [-1e9] * 3
        tris = 0
        for prim in mesh["primitives"]:
            assert "NORMAL" in prim["attributes"] and "TANGENT" in prim["attributes"] and "TEXCOORD_0" in prim["attributes"]
            pa = accessors[prim["attributes"]["POSITION"]]
            mn = [min(mn[i], pa["min"][i]) for i in range(3)]
            mx = [max(mx[i], pa["max"][i]) for i in range(3)]
            tris += accessors[prim["indices"]]["count"] // 3
        total_tris += tris
        if name.startswith("CHARM_"):
            charm_names.add(name)
            charm_tris += tris
            assert mn[1] >= -0.128 and abs(mx[1]) <= 0.004, f"{name} bad Y pivot bounds: {mn[1]}..{mx[1]}"
            assert (mx[0] - mn[0]) <= 0.072 and (mx[2] - mn[2]) <= 0.072, f"{name} width > 0.07m: {mn}..{mx}"
        print(f"  '{name}': tris={tris:,} min={[round(x,3) for x in mn]} max={[round(x,3) for x in mx]}")
    expected_charms = {f"CHARM_{i:02d}" for i in range(1, 21)}
    assert charm_names == expected_charms, f"Missing charms: {expected_charms - charm_names}"
    print(f"[GLB VERIFY] Total custom_parts tris = {total_tris:,} (20 charms = {charm_tris:,} tris)")


# ==============================================================================
# Cycles OptiX QA Showcase Renders
# ==============================================================================

def _setup_studio_lights(scene: bpy.types.Scene):
    world = bpy.data.worlds.new("StudioWorld")
    scene.world = world
    bg = world.node_tree.nodes.get("Background")
    bg.inputs["Color"].default_value = (0.04, 0.045, 0.055, 1.0)
    bg.inputs["Strength"].default_value = 0.6

    def add_area(name, loc_gltf, target_gltf, energy, size, col=(1.0, 0.98, 0.95)):
        ld = bpy.data.lights.new(name, type="AREA")
        ld.energy = energy
        ld.size = size
        ld.color = col
        lo = bpy.data.objects.new(name, ld)
        bpy.context.collection.objects.link(lo)
        lo.location = g2b(*loc_gltf)
        lo.rotation_euler = (g2b(*target_gltf) - lo.location).to_track_quat("-Z", "Y").to_euler()
        return lo

    add_area("KeyLight", (1.2, 1.8, 3.5), (0.0, 0.3, 0.0), 140.0, 2.5, (1.0, 0.98, 0.94))
    add_area("FillLight", (-2.2, 1.4, 3.8), (0.0, 0.3, 0.0), 110.0, 2.5, (0.88, 0.94, 1.0))
    add_area("RimLight", (0.0, 1.6, -2.5), (0.0, 0.3, 0.0), 80.0, 2.2, (0.95, 0.97, 1.0))


def _render_cam(scene, loc_gltf: Vector, target_gltf: Vector, lens_mm: float, out_path: Path):
    cam_data = bpy.data.cameras.new("QACam")
    cam_data.lens = lens_mm
    cam_data.clip_start = 0.02
    cam_obj = bpy.data.objects.new("QACam", cam_data)
    bpy.context.collection.objects.link(cam_obj)
    cam_obj.location = g2b(*loc_gltf)
    cam_obj.rotation_euler = (g2b(*target_gltf) - cam_obj.location).to_track_quat("-Z", "Y").to_euler()
    scene.camera = cam_obj
    scene.render.filepath = str(out_path)
    bpy.ops.render.render(write_still=True)
    bpy.data.objects.remove(cam_obj, do_unlink=True)
    print(f"[RENDER] Saved {out_path}")


def render_qa_showcases(args, wheels: list[bpy.types.Object], rims: list[bpy.types.Object],
                        accs: list[bpy.types.Object], charms: list[bpy.types.Object]):
    args.render_dir.mkdir(parents=True, exist_ok=True)
    scene = bpy.context.scene
    configure_cycles_optix(scene, samples=args.render_samples)
    scene.render.resolution_x = 1280
    scene.render.resolution_y = 720
    scene.render.image_settings.file_format = "PNG"
    _setup_studio_lights(scene)

    all_parts = wheels + rims + accs + charms

    # 1. 20 Viral Mirror Charms Showcase Grid (5 cols x 4 rows, top pivot hanging rail!)
    for o in all_parts:
        o.hide_render = o not in charms
    saved_charm_xform = {o: (o.location.copy(), o.rotation_euler.copy()) for o in charms}
    for idx, ch in enumerate(charms):
        col = idx % 5
        row = idx // 5
        ch.location = g2b((col - 2.0) * 0.110, (1.5 - row) * 0.145 + 0.060, 0.0)
        ch.rotation_euler = Euler((0.0, 0.0, -0.22), "XYZ")  # Slight 3/4 turn so 3D depth shines!
    _render_cam(scene, Vector((0.0, -0.01, 1.15)), Vector((0.0, -0.01, 0.0)), 36.0,
                args.render_dir / "viral_charms_20_grid.png")
    for o, (loc, rot) in saved_charm_xform.items():
        o.location = loc
        o.rotation_euler = rot

    # 2. Live Driver-POV Cockpit Charm & Custom Cab Preview (inside jdm_gt_cockpit.glb!)
    if args.cockpit_glb.exists():
        bpy.ops.import_scene.gltf(filepath=str(args.cockpit_glb))
        for o in list(bpy.context.scene.objects):
            if o.name == "SteeringWheel":
                o.hide_render = True
        show_set = {"WHEEL_CARBON_GT3", "CHARM_08", "ACC_DASH_MASCOT",
                    "ACC_BOOST_POD", "ACC_TURBO_TIMER", "SWITCH_CARBON_TOGGLE", "KNOB_KATANA_HILT"}
        for o in all_parts:
            o.hide_render = o.name not in show_set
        w_gt3 = next(w for w in wheels if w.name == "WHEEL_CARBON_GT3")
        w_gt3.location = g2b(-0.33, 0.79, -0.22)
        w_gt3.rotation_euler = Euler((-0.34, 0.0, 0.0), "XYZ")

        # Mount CHARM_08 (Golden Maneki-Neko) at canonical mirror mount (0.0, 1.215, -0.24)
        # with live pendulum swing (roll = +0.16 rad, pitch = -0.06 rad) around local (0,0,0)!
        c_neko = next(c for c in charms if c.name == "CHARM_08")
        c_neko.location = g2b(0.0, 1.215, -0.24)
        c_neko.rotation_euler = Euler((-0.06, 0.16, 0.25), "XYZ")

        # Studio showroom sky & soft interior cabin lighting
        bg = scene.world.node_tree.nodes.get("Background")
        bg.inputs["Color"].default_value = (0.07, 0.085, 0.115, 1.0)
        bg.inputs["Strength"].default_value = 0.85

        ld = bpy.data.lights.new("CabinFill", type="AREA")
        ld.energy = 10.0
        ld.size = 0.85
        lo = bpy.data.objects.new("CabinFill", ld)
        bpy.context.collection.objects.link(lo)
        lo.location = g2b(-0.05, 1.28, 0.12)
        lo.rotation_euler = (g2b(-0.05, 0.85, -0.28) - lo.location).to_track_quat("-Z", "Y").to_euler()

        # Driver eye POV (-0.33, 1.06, 0.22) looking toward mirror + wheel + dash + console
        _render_cam(scene, Vector((-0.33, 1.06, 0.22)), Vector((-0.14, 0.94, -0.42)), 18.0,
                    args.render_dir / "cockpit_live_charm_preview.png")


def main():
    args = parse_args()
    clear_scene()
    mats, mat_map = build_materials()

    wheels = build_steering_wheels(mats, mat_map)
    rims = build_custom_rims(mats, mat_map)
    accs = build_cabin_accessories(mats, mat_map)
    charms = build_viral_charms(mats, mat_map)
    all_parts = wheels + rims + accs + charms

    export_custom_parts_glb(args.glb_out, all_parts)
    verify_custom_parts_glb(args.glb_out)

    if not args.skip_render:
        render_qa_showcases(args, wheels, rims, accs, charms)


if __name__ == "__main__":
    main()
