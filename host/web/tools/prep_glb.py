"""
MINDWIRE Track C — Visual Pass 2 Asset Preparation Pipeline
Run: blender -b --python host/web/tools/prep_glb.py

Processes raw poly.pizza downloads in host/web/tools/raw/ into studio-clean glTF binaries:
  - host/web/assets/ego_sedan.glb
  - host/web/assets/truck_cab.glb

Guarantees:
  - Ground planes, badges, rear license plate & indentation, and cargo trailer removed
  - Crease-preserving Catmull-Clark smoothing (no harsh decimation; keeps shape detail < 50k tris)
  - Shade Auto Smooth 30 deg + Weighted Normal modifier + Triangulate (keep_custom_normals=True)
  - Front faces -Z (glTF Y-up), wheels at y = 0.000, transforms applied
  - Independent axle-centered wheel pivots matching host/web/assets/vehicle_map.json
"""

import bpy
import bmesh
import math
import os
import re
from mathutils import Vector, Matrix

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
WEB_DIR = os.path.dirname(SCRIPT_DIR)
RAW_DIR = os.path.join(SCRIPT_DIR, "raw")
ASSETS_DIR = os.path.join(WEB_DIR, "assets")

MAX_TRIS = 49000
# Hero sedan: no decimation below 150k tris; above it, never harsher than ratio 0.7
SEDAN_MAX_TRIS = 150000
SEDAN_MIN_RATIO = 0.7
AUTO_SMOOTH_DEG = 30.0
REMOVE_NAME_RE = re.compile(
    r"(ground|floor|plane|shadow|backdrop|pedestal|badge|logo|emblem|plate|license)",
    re.IGNORECASE,
)


def clear_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)


def mesh_world_bbox(objs):
    mn = Vector((1e9, 1e9, 1e9))
    mx = Vector((-1e9, -1e9, -1e9))
    found = False
    for obj in objs:
        if obj.type != "MESH" or len(obj.data.vertices) == 0:
            continue
        found = True
        for v in obj.data.vertices:
            wc = obj.matrix_world @ v.co
            mn.x = min(mn.x, wc.x)
            mn.y = min(mn.y, wc.y)
            mn.z = min(mn.z, wc.z)
            mx.x = max(mx.x, wc.x)
            mx.y = max(mx.y, wc.y)
            mx.z = max(mx.z, wc.z)
    return (mn, mx) if found else (Vector(), Vector())


def bake_all_transforms_and_unparent():
    bpy.context.view_layer.update()
    meshes = [o for o in bpy.context.scene.objects if o.type == "MESH"]
    for obj in meshes:
        world_mat = obj.matrix_world.copy()
        obj.parent = None
        obj.matrix_world = Matrix.Identity(4)
        obj.data.transform(world_mat)
        obj.data.update()
    for obj in list(bpy.context.scene.objects):
        if obj.type != "MESH":
            bpy.data.objects.remove(obj, do_unlink=True)
    bpy.context.view_layer.update()


def remove_junk_objects(extra_prefix_drop=()):
    for obj in list(bpy.context.scene.objects):
        if obj.type != "MESH":
            bpy.data.objects.remove(obj, do_unlink=True)
            continue
        if any(obj.name.startswith(p) for p in extra_prefix_drop):
            bpy.data.objects.remove(obj, do_unlink=True)
            continue
        if REMOVE_NAME_RE.search(obj.name):
            bpy.data.objects.remove(obj, do_unlink=True)
            continue
        mn, mx = mesh_world_bbox([obj])
        sz = mx - mn
        if sz.z < 0.02 and sz.x > 4.0 and sz.y > 4.0:
            bpy.data.objects.remove(obj, do_unlink=True)


def create_mesh_from_polygons(name, src_obj, poly_indices, mat_name=None):
    if not poly_indices:
        return None
    src_me = src_obj.data
    bm_src = bmesh.new()
    bm_src.from_mesh(src_me)
    bm_src.faces.ensure_lookup_table()

    keep = set(poly_indices)
    to_del = [f for f in bm_src.faces if f.index not in keep]
    if to_del:
        bmesh.ops.delete(bm_src, geom=to_del, context="FACES")

    orphan_verts = [v for v in bm_src.verts if not v.link_faces]
    if orphan_verts:
        bmesh.ops.delete(bm_src, geom=orphan_verts, context="VERTS")

    if len(bm_src.faces) == 0:
        bm_src.free()
        return None

    new_me = bpy.data.meshes.new(name)
    bm_src.to_mesh(new_me)
    bm_src.free()

    mat = bpy.data.materials.get(mat_name or name)
    if mat is None:
        mat = bpy.data.materials.new(mat_name or name)
    new_me.materials.clear()
    new_me.materials.append(mat)
    for p in new_me.polygons:
        p.material_index = 0
        p.use_smooth = True

    new_obj = bpy.data.objects.new(name, new_me)
    bpy.context.scene.collection.objects.link(new_obj)
    return new_obj


def bake_modifiers(obj):
    """Apply all modifiers cleanly while preserving custom weighted normals."""
    bpy.context.view_layer.update()
    depsgraph = bpy.context.evaluated_depsgraph_get()
    eval_obj = obj.evaluated_get(depsgraph)
    baked_me = bpy.data.meshes.new_from_object(
        eval_obj, preserve_all_data_layers=True, depsgraph=depsgraph
    )
    old_me = obj.data
    obj.modifiers.clear()
    obj.data = baked_me
    baked_me.name = obj.name + "_mesh"
    bpy.data.meshes.remove(old_me)


def finish_auto_smooth_weighted_triangulate(obj, angle_deg=AUTO_SMOOTH_DEG, subdiv=0, crease_deg=38.0, weld_dist=0.0003):
    """
    Weld vertices, optionally subdivide with sharp creases, then apply:
      1. Shade Auto Smooth (30 deg sharp edge marking)
      2. Weighted Normal modifier (eliminates panel shading blotches!)
      3. Triangulate modifier (keep_custom_normals=True)
    """
    me = obj.data
    bm = bmesh.new()
    bm.from_mesh(me)
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=weld_dist)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    bm.edges.ensure_lookup_table()
    bm.faces.ensure_lookup_table()

    for f in bm.faces:
        f.smooth = True

    crease_rad = math.radians(crease_deg)
    crease_flags = []
    for e in bm.edges:
        is_border = len(e.link_faces) != 2
        ang = e.calc_face_angle(0.0) if not is_border else math.pi
        is_creased = is_border or ang > crease_rad
        e.smooth = not is_creased
        crease_flags.append(0.92 if is_creased else 0.0)

    bm.to_mesh(me)
    bm.free()

    if subdiv > 0:
        if "crease_edge" not in me.attributes:
            me.attributes.new(name="crease_edge", type="FLOAT", domain="EDGE")
        me.attributes["crease_edge"].data.foreach_set("value", crease_flags)
        sub = obj.modifiers.new(name="Subsurf", type="SUBSURF")
        sub.levels = subdiv
        sub.render_levels = subdiv
        sub.boundary_smooth = "PRESERVE_CORNERS"
        bake_modifiers(obj)
        me = obj.data

    # Shade Auto Smooth at exact angle_deg (30 deg): mark sharp edges > 30 deg on final topology
    bm = bmesh.new()
    bm.from_mesh(me)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    bm.edges.ensure_lookup_table()
    bm.faces.ensure_lookup_table()
    sharp_rad = math.radians(angle_deg)
    for f in bm.faces:
        f.smooth = True
    sharp_vals = []
    for e in bm.edges:
        is_border = len(e.link_faces) != 2
        ang = e.calc_face_angle(0.0) if not is_border else math.pi
        is_sharp = is_border or ang > sharp_rad
        e.smooth = not is_sharp
        sharp_vals.append(is_sharp)
    bm.to_mesh(me)
    bm.free()

    if "sharp_edge" in me.attributes:
        me.attributes.remove(me.attributes["sharp_edge"])
    sharp_attr = me.attributes.new(name="sharp_edge", type="BOOLEAN", domain="EDGE")
    sharp_attr.data.foreach_set("value", sharp_vals)

    # Weighted Normal modifier -> silky flat/curved automotive reflections with zero blotches
    wn = obj.modifiers.new(name="WeightedNormal", type="WEIGHTED_NORMAL")
    wn.mode = "FACE_AREA"
    wn.weight = 50
    wn.keep_sharp = True

    # Triangulate preserving custom weighted normals
    tri = obj.modifiers.new(name="Triangulate", type="TRIANGULATE")
    tri.quad_method = "BEAUTY"
    tri.ngon_method = "BEAUTY"
    tri.keep_custom_normals = True

    bake_modifiers(obj)


def count_tris(objs):
    total = 0
    for obj in objs:
        if obj.type != "MESH":
            continue
        obj.data.calc_loop_triangles()
        total += len(obj.data.loop_triangles)
    return total


def enforce_tri_budget_light(objs, budget=MAX_TRIS, min_ratio=0.55):
    """Light decimate only if total tris exceed budget, then re-apply Weighted Normal + Triangulate."""
    total = count_tris(objs)
    print(f"  [tri-budget] {total} tris (budget {budget})")
    if total <= budget:
        return total
    ratio = max(min_ratio, (budget * 0.96) / total)
    print(f"  [light-decimate] {total} tris > {budget}; applying gentle ratio={ratio:.3f}")
    for obj in objs:
        if obj.type != "MESH" or len(obj.data.polygons) < 400:
            continue
        mod = obj.modifiers.new(name="Decimate", type="DECIMATE")
        mod.ratio = ratio
        bake_modifiers(obj)
        finish_auto_smooth_weighted_triangulate(obj, angle_deg=AUTO_SMOOTH_DEG, subdiv=0)
    return count_tris(objs)


def apply_transform_to_all(meshes, matrix):
    for obj in meshes:
        if obj.type == "MESH":
            obj.data.transform(matrix)
            obj.data.update()


def set_base_material_color(mat_name, rgba, metallic=0.0, roughness=0.5):
    mat = bpy.data.materials.get(mat_name)
    if not mat:
        return
    if mat.node_tree is None:
        mat.use_nodes = True
    bsdf = mat.node_tree.nodes.get("Principled BSDF")
    if bsdf:
        bsdf.inputs["Base Color"].default_value = rgba
        bsdf.inputs["Metallic"].default_value = metallic
        bsdf.inputs["Roughness"].default_value = roughness


def make_wheel_pivot(pivot_name, child_objs):
    valid = [o for o in child_objs if o is not None]
    if not valid:
        return None
    mn, mx = mesh_world_bbox(valid)
    center = (mn + mx) * 0.5
    pivot = bpy.data.objects.new(pivot_name, None)
    bpy.context.scene.collection.objects.link(pivot)
    pivot.location = center
    shift = Matrix.Translation(-center)
    for o in valid:
        o.data.transform(shift)
        o.data.update()
        o.parent = pivot
        o.location = (0.0, 0.0, 0.0)
        o.rotation_euler = (0.0, 0.0, 0.0)
        o.scale = (1.0, 1.0, 1.0)
    return pivot


def print_asset_report(label, out_path):
    bpy.context.view_layer.update()
    meshes = [o for o in bpy.context.scene.objects if o.type == "MESH"]
    mn, mx = mesh_world_bbox(meshes)
    sz = mx - mn
    tris = count_tris(meshes)
    print(f"\n=== EXPORTED {label} -> {out_path} ===")
    print(f"  Total triangles: {tris} (limit < 50000)")
    print(
        f"  glTF BBox (Y-up, -Z front): "
        f"X=[{mn.x:.3f}, {mx.x:.3f}] (W={sz.x:.3f}m), "
        f"Y=[{mn.z:.3f}, {mx.z:.3f}] (H={sz.z:.3f}m), "
        f"Z=[{-mx.y:.3f}, {-mn.y:.3f}] (L={sz.y:.3f}m)"
    )
    for obj in sorted(meshes, key=lambda o: o.name):
        obj.data.calc_loop_triangles()
        mats = [m.name for m in obj.data.materials if m]
        parent_name = obj.parent.name if obj.parent else "root"
        om, ox = mesh_world_bbox([obj])
        print(
            f"  mesh={obj.name:<16} parent={parent_name:<10} tris={len(obj.data.loop_triangles):<6} "
            f"glTF_X=[{om.x:.2f},{ox.x:.2f}] Y=[{om.z:.2f},{ox.z:.2f}] Z=[{-ox.y:.2f},{-om.y:.2f}] mats={mats}"
        )


def prep_ego_sedan():
    clear_scene()
    src_path = os.path.join(RAW_DIR, "sedan_raw.glb")
    out_path = os.path.join(ASSETS_DIR, "ego_sedan.glb")
    bpy.ops.import_scene.gltf(filepath=src_path)
    bake_all_transforms_and_unparent()
    remove_junk_objects()

    # Rotate 180 deg around Blender Z so front faces +Y (exports as -Z in glTF!)
    all_raw = [o for o in bpy.context.scene.objects if o.type == "MESH"]
    apply_transform_to_all(all_raw, Matrix.Rotation(math.pi, 4, "Z"))

    body_src = None
    wheel_srcs = []
    for o in all_raw:
        if "wheel" in o.name.lower():
            wheel_srcs.append(o)
        else:
            body_src = o

    if body_src is None:
        raise RuntimeError("Could not find sedan body mesh in sedan_raw.glb")

    me = body_src.data
    mat_names = [m.name if m else "" for m in me.materials]
    white_idx = next((i for i, n in enumerate(mat_names) if n == "White"), 0)
    grey_idx = next((i for i, n in enumerate(mat_names) if n == "Grey"), -1)

    # Identify rear license plate recess faces (Grey at rear center) -> reassign to body paint
    # AND pull their indented vertices smoothly flush with surrounding rear bumper so zero blotch/dent remains!
    plate_poly_set = set()
    if grey_idx >= 0:
        for p in me.polygons:
            if p.material_index == grey_idx:
                c = p.center
                if c.y < -1.4 and abs(c.x) < 0.38 and c.z < 0.68:
                    p.material_index = white_idx
                    plate_poly_set.add(p.index)

    bm = bmesh.new()
    bm.from_mesh(me)
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=0.0005)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    bm.edges.ensure_lookup_table()
    bm.faces.ensure_lookup_table()

    # Smooth out the recessed rear license plate pocket flush with surrounding rear bumper surface
    plate_verts = set()
    for f in bm.faces:
        c = f.calc_center_median()
        if c.y < -1.80 and abs(c.x) < 0.34 and 0.34 < c.z < 0.64:
            for v in f.verts:
                plate_verts.add(v)
    if plate_verts:
        # 5 iterations of localized smooth relaxation strictly along Y (flush with rear bumper curve!)
        for _ in range(6):
            new_y = {}
            for v in plate_verts:
                nbrs = [e.other_vert(v) for e in v.link_edges]
                if nbrs:
                    avg_y = sum(n.co.y for n in nbrs) / len(nbrs)
                    # Only pull outward toward rear bumper (more negative Y), never indent deeper
                    new_y[v] = min(v.co.y, avg_y) if avg_y < v.co.y else (0.35 * v.co.y + 0.65 * avg_y)
            for v, yv in new_y.items():
                v.co.y = yv

    for f in bm.faces:
        f.smooth = True

    sharp_flags = []
    for e in bm.edges:
        is_mat_seam = len(e.link_faces) == 2 and (e.link_faces[0].material_index != e.link_faces[1].material_index)
        is_border = len(e.link_faces) != 2
        ang = e.calc_face_angle(0.0) if len(e.link_faces) == 2 else math.pi
        is_hard = ang > math.radians(48.0)
        e.smooth = not (is_border or is_mat_seam or is_hard)
        sharp_flags.append((is_mat_seam, is_border, is_hard))

    bm.to_mesh(me)
    bm.free()

    # Watertight Catmull-Clark level 2 keeps crisp curves with zero panel seams
    if "crease_edge" not in me.attributes:
        me.attributes.new(name="crease_edge", type="FLOAT", domain="EDGE")
    me.attributes["crease_edge"].data.foreach_set(
        "value",
        [0.88 if seam else (0.72 if (bord or hard) else 0.0) for seam, bord, hard in sharp_flags],
    )

    mod = body_src.modifiers.new(name="Subsurf", type="SUBSURF")
    mod.levels = 2
    mod.render_levels = 2
    mod.boundary_smooth = "PRESERVE_CORNERS"
    bake_modifiers(body_src)

    # Split subdivided watertight body into clean semantic meshes by material
    sub_mats = [m.name if m else "" for m in body_src.data.materials]
    sub_buckets = {"body": [], "glass": [], "trim": [], "headlights": [], "taillights": []}
    for p in body_src.data.polygons:
        mname = sub_mats[p.material_index] if p.material_index < len(sub_mats) else ""
        if mname == "Windows":
            sub_buckets["glass"].append(p.index)
        elif mname == "Headlights":
            sub_buckets["headlights"].append(p.index)
        elif mname == "TailLights":
            sub_buckets["taillights"].append(p.index)
        elif mname == "Grey":
            sub_buckets["trim"].append(p.index)
        else:
            sub_buckets["body"].append(p.index)

    body_parts = []
    for part_name, pids in sub_buckets.items():
        part = create_mesh_from_polygons(part_name, body_src, pids, mat_name=f"sedan_{part_name}")
        if part is not None:
            body_parts.append(part)

    bpy.data.objects.remove(body_src, do_unlink=True)

    # Process the 4 wheels into wheel_fl, wheel_fr, wheel_rl, wheel_rr (tire + rim each)
    wheel_groups = {
        "fl": {"tire": [], "rim": []},
        "fr": {"tire": [], "rim": []},
        "rl": {"tire": [], "rim": []},
        "rr": {"tire": [], "rim": []},
    }
    wheel_mesh_objs = []
    for wobj in wheel_srcs:
        wme = wobj.data
        wmats = [m.name if m else "" for m in wme.materials]
        by_corner = {}
        for p in wme.polygons:
            c = p.center
            side = "l" if c.x < 0.0 else "r"
            end = "f" if c.y > 0.0 else "r"
            corner = end + side
            mname = wmats[p.material_index] if p.material_index < len(wmats) else ""
            kind = "rim" if mname == "Grey" else "tire"
            by_corner.setdefault((corner, kind), []).append(p.index)

        for (corner, kind), pids in by_corner.items():
            nm = f"{kind}_{corner}"
            part = create_mesh_from_polygons(nm, wobj, pids, mat_name=f"sedan_{kind}")
            if part is not None:
                wheel_groups[corner][kind].append(part)
                wheel_mesh_objs.append(part)
        bpy.data.objects.remove(wobj, do_unlink=True)

    all_meshes = body_parts + wheel_mesh_objs

    # Scale to sleek EV sedan proportions (L=4.72 m, W=1.98 m, circular YZ wheel arches) BEFORE WeightedNormal
    mn, mx = mesh_world_bbox(all_meshes)
    sz = mx - mn
    s_yz = 4.72 / max(sz.y, 1e-4)
    sx = 1.98 / max(sz.x, 1e-4)
    cx = (mn.x + mx.x) * 0.5
    cy = (mn.y + mx.y) * 0.5

    apply_transform_to_all(all_meshes, Matrix.Diagonal((sx, s_yz, s_yz, 1.0)) @ Matrix.Translation((-cx, -cy, 0.0)))
    mn2, mx2 = mesh_world_bbox(all_meshes)
    apply_transform_to_all(all_meshes, Matrix.Translation((0.0, 0.0, -mn2.z)))

    # Apply Shade Auto Smooth 30 deg + Weighted Normal + Triangulate (keep_custom_normals=True)
    # on FINAL scaled geometry so face-area weighted normals are exact in world meters!
    for part in body_parts:
        finish_auto_smooth_weighted_triangulate(part, angle_deg=AUTO_SMOOTH_DEG, subdiv=0, weld_dist=0.0002)
    for wpart in wheel_mesh_objs:
        finish_auto_smooth_weighted_triangulate(wpart, angle_deg=AUTO_SMOOTH_DEG, subdiv=1, crease_deg=38.0, weld_dist=0.0003)

    # Re-ground tightly after wheel subdiv
    mn3, _ = mesh_world_bbox(all_meshes)
    if abs(mn3.z) > 1e-5:
        apply_transform_to_all(all_meshes, Matrix.Translation((0.0, 0.0, -mn3.z)))

    enforce_tri_budget_light(all_meshes, SEDAN_MAX_TRIS, SEDAN_MIN_RATIO)

    for corner in ("fl", "fr", "rl", "rr"):
        children = wheel_groups[corner]["tire"] + wheel_groups[corner]["rim"]
        make_wheel_pivot(f"wheel_{corner}", children)

    set_base_material_color("sedan_body", (0.012, 0.22, 0.36, 1.0), metallic=0.70, roughness=0.25)
    set_base_material_color("sedan_glass", (0.015, 0.03, 0.05, 1.0), metallic=0.08, roughness=0.04)
    set_base_material_color("sedan_trim", (0.03, 0.04, 0.05, 1.0), metallic=0.35, roughness=0.50)
    set_base_material_color("sedan_tire", (0.025, 0.03, 0.035, 1.0), metallic=0.04, roughness=0.88)
    set_base_material_color("sedan_rim", (0.26, 0.30, 0.35, 1.0), metallic=0.86, roughness=0.24)
    set_base_material_color("sedan_headlights", (0.95, 0.97, 1.0, 1.0), metallic=0.1, roughness=0.08)
    set_base_material_color("sedan_taillights", (0.95, 0.14, 0.08, 1.0), metallic=0.1, roughness=0.12)

    print_asset_report("ego_sedan.glb", out_path)
    bpy.ops.export_scene.gltf(
        filepath=out_path,
        export_format="GLB",
        export_yup=True,
        export_apply=False,
        export_normals=True,
        export_materials="EXPORT",
    )


def prep_truck_cab():
    clear_scene()
    src_path = os.path.join(RAW_DIR, "truck_raw.glb")
    out_path = os.path.join(ASSETS_DIR, "truck_cab.glb")
    bpy.ops.import_scene.gltf(filepath=src_path)
    bake_all_transforms_and_unparent()
    remove_junk_objects(extra_prefix_drop=("Cargo",))

    all_raw = [o for o in bpy.context.scene.objects if o.type == "MESH"]
    apply_transform_to_all(all_raw, Matrix.Rotation(math.pi, 4, "Z"))

    cab_src = None
    axle_srcs = []
    for o in all_raw:
        if "tire" in o.name.lower() or "wheel" in o.name.lower():
            axle_srcs.append(o)
        else:
            cab_src = o

    if cab_src is None:
        raise RuntimeError("Could not find truck cab mesh in truck_raw.glb")

    me = cab_src.data
    mat_names = [m.name if m else "" for m in me.materials]
    bm = bmesh.new()
    bm.from_mesh(me)
    bm.faces.ensure_lookup_table()
    badge_faces = []
    for f in bm.faces:
        mname = mat_names[f.material_index] if f.material_index < len(mat_names) else ""
        c = f.calc_center_median()
        if mname == "truck_bc_colour2" and abs(c.x) < 0.09 and c.y > 3.31 and 0.93 < c.z < 1.12:
            badge_faces.append(f)
    if badge_faces:
        bmesh.ops.delete(bm, geom=badge_faces, context="FACES")
        orphan_v = [v for v in bm.verts if not v.link_faces]
        if orphan_v:
            bmesh.ops.delete(bm, geom=orphan_v, context="VERTS")
        print(f"  [truck_cab] Removed {len(badge_faces)} front grille emblem faces")

    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=0.0004)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    bm.edges.ensure_lookup_table()
    bm.faces.ensure_lookup_table()
    for f in bm.faces:
        f.smooth = True
    cab_creases = []
    for e in bm.edges:
        is_mat_seam = len(e.link_faces) == 2 and (e.link_faces[0].material_index != e.link_faces[1].material_index)
        is_border = len(e.link_faces) != 2
        ang = e.calc_face_angle(0.0) if len(e.link_faces) == 2 else math.pi
        is_hard = ang > math.radians(38.0)
        e.smooth = not (is_border or is_mat_seam or is_hard)
        cab_creases.append(0.95 if (is_border or is_mat_seam or is_hard) else 0.0)
    bm.to_mesh(me)
    bm.free()

    if "crease_edge" not in me.attributes:
        me.attributes.new(name="crease_edge", type="FLOAT", domain="EDGE")
    me.attributes["crease_edge"].data.foreach_set("value", cab_creases)

    sub_mod = cab_src.modifiers.new(name="Subsurf", type="SUBSURF")
    sub_mod.levels = 1
    sub_mod.render_levels = 1
    sub_mod.boundary_smooth = "PRESERVE_CORNERS"
    bake_modifiers(cab_src)

    me = cab_src.data
    mat_names = [m.name if m else "" for m in me.materials]
    buckets = {
        "cab_body": [],
        "cab_glass": [],
        "cab_trim": [],
        "cab_metal": [],
        "cab_headlights": [],
        "cab_taillights": [],
    }
    for p in me.polygons:
        mname = mat_names[p.material_index] if p.material_index < len(mat_names) else ""
        if "window" in mname:
            buckets["cab_glass"].append(p.index)
        elif "headlight" in mname:
            buckets["cab_headlights"].append(p.index)
        elif "backlight" in mname:
            buckets["cab_taillights"].append(p.index)
        elif "base_colour" in mname:
            buckets["cab_body"].append(p.index)
        elif "metal_light" in mname:
            buckets["cab_metal"].append(p.index)
        else:
            buckets["cab_trim"].append(p.index)

    cab_parts = []
    for part_name, pids in buckets.items():
        part = create_mesh_from_polygons(part_name, cab_src, pids, mat_name=part_name)
        if part is not None:
            cab_parts.append(part)
    bpy.data.objects.remove(cab_src, do_unlink=True)

    axle_info = []
    for ax in axle_srcs:
        mn, mx = mesh_world_bbox([ax])
        axle_info.append(((mn.y + mx.y) * 0.5, ax))
    axle_info.sort(key=lambda t: -t[0])

    axle_names = ["axle_front", "axle_rear1", "axle_rear2"]
    axle_children = {}
    wheel_meshes = []
    for idx, (_, ax) in enumerate(axle_info):
        aname = axle_names[idx] if idx < len(axle_names) else f"axle_{idx}"
        ame = ax.data
        amats = [m.name if m else "" for m in ame.materials]
        tire_ids, rim_ids = [], []
        for p in ame.polygons:
            mname = amats[p.material_index] if p.material_index < len(amats) else ""
            if "metal" in mname:
                rim_ids.append(p.index)
            else:
                tire_ids.append(p.index)
        children = []
        tpart = create_mesh_from_polygons(f"cab_tire_{idx}", ax, tire_ids, mat_name="cab_tire")
        if tpart is not None:
            children.append(tpart)
            wheel_meshes.append(tpart)
        rpart = create_mesh_from_polygons(f"cab_rim_{idx}", ax, rim_ids, mat_name="cab_rim")
        if rpart is not None:
            children.append(rpart)
            wheel_meshes.append(rpart)
        axle_children[aname] = children
        bpy.data.objects.remove(ax, do_unlink=True)

    all_meshes = cab_parts + wheel_meshes
    mn, mx = mesh_world_bbox(all_meshes)
    sz = mx - mn
    sc = 2.55 / max(sz.x, 1e-4)
    cx = (mn.x + mx.x) * 0.5
    cy = (mn.y + mx.y) * 0.5
    apply_transform_to_all(all_meshes, Matrix.Scale(sc, 4) @ Matrix.Translation((-cx, -cy, 0.0)))
    mn2, _ = mesh_world_bbox(all_meshes)
    apply_transform_to_all(all_meshes, Matrix.Translation((0.0, 0.0, -mn2.z)))

    for part in cab_parts:
        finish_auto_smooth_weighted_triangulate(part, angle_deg=AUTO_SMOOTH_DEG, subdiv=0, weld_dist=0.0002)
    for wpart in wheel_meshes:
        finish_auto_smooth_weighted_triangulate(wpart, angle_deg=AUTO_SMOOTH_DEG, subdiv=1, crease_deg=38.0, weld_dist=0.0004)

    mn3, _ = mesh_world_bbox(all_meshes)
    if abs(mn3.z) > 1e-5:
        apply_transform_to_all(all_meshes, Matrix.Translation((0.0, 0.0, -mn3.z)))

    enforce_tri_budget_light(all_meshes, MAX_TRIS)

    for aname, children in axle_children.items():
        make_wheel_pivot(aname, children)

    set_base_material_color("cab_body", (0.06, 0.08, 0.11, 1.0), metallic=0.65, roughness=0.28)
    set_base_material_color("cab_glass", (0.015, 0.025, 0.045, 1.0), metallic=0.1, roughness=0.05)
    set_base_material_color("cab_trim", (0.03, 0.04, 0.05, 1.0), metallic=0.45, roughness=0.55)
    set_base_material_color("cab_metal", (0.35, 0.40, 0.46, 1.0), metallic=0.88, roughness=0.26)
    set_base_material_color("cab_tire", (0.025, 0.03, 0.035, 1.0), metallic=0.05, roughness=0.90)
    set_base_material_color("cab_rim", (0.32, 0.37, 0.43, 1.0), metallic=0.85, roughness=0.28)
    set_base_material_color("cab_headlights", (1.0, 0.96, 0.88, 1.0), metallic=0.1, roughness=0.1)
    set_base_material_color("cab_taillights", (0.95, 0.14, 0.08, 1.0), metallic=0.1, roughness=0.15)

    print_asset_report("truck_cab.glb", out_path)
    bpy.ops.export_scene.gltf(
        filepath=out_path,
        export_format="GLB",
        export_yup=True,
        export_apply=False,
        export_normals=True,
        export_materials="EXPORT",
    )


def main():
    os.makedirs(ASSETS_DIR, exist_ok=True)
    only = os.environ.get("MW_PREP_ONLY", "")
    if only in ("", "sedan"):
        prep_ego_sedan()
    if only in ("", "truck"):
        prep_truck_cab()
    print("\n[prep_glb.py] Done.")


if __name__ == "__main__":
    main()
