"""Read a composed robot USD stage in OpenUSD, Unreal Editor, or Isaac Sim."""

from __future__ import annotations

import importlib
import json
import math
import os
import sys
from collections.abc import Callable, Iterable, Sequence
from pathlib import Path
from typing import Any

# PhysX uses PX_MAX_REAL for unbreakable joints and writes it to USD float attributes.
UNBREAKABLE_JOINT_LIMITS = (math.inf, float.fromhex("0x1.fffffep+127"))

_Point3 = tuple[float, float, float]
_Face3 = tuple[int, int, int]


def compact_geometry(
    points: Iterable[Sequence[float]],
    faces: Iterable[Sequence[int]],
    flip: bool,
) -> tuple[list[tuple[float, ...]], list[list[int]]]:
    """Share coincident vertices within a rigid USD prim, such as STL imports."""
    unique: dict[tuple[float, ...], int] = {}
    vertex_ids = [unique.setdefault(tuple(float(v) for v in point), len(unique)) for point in points]
    triangles: list[list[int]] = []
    for a, b, c in faces:
        triangle = [vertex_ids[i] for i in ((a, c, b) if flip else (a, b, c))]
        if len(set(triangle)) == 3:
            triangles.append(triangle)
    return list(unique), triangles


def physx_hull_reader(stage: Any) -> Callable[[Any], list[list[_Point3]]]:
    omni_physx = importlib.import_module("omni.physx")
    bindings = importlib.import_module("omni.physx.bindings._physx")
    physics_schema_tools = importlib.import_module("pxr.PhysicsSchemaTools")
    usd_utils = importlib.import_module("pxr.UsdUtils")
    physx_result = bindings.PhysxCollisionRepresentationResult
    stage_id = usd_utils.StageCache.Get().Insert(stage).ToLongInt()
    cooking = omni_physx.get_physx_cooking_interface()

    def read(path: Any) -> list[list[_Point3]]:
        hulls: list[list[_Point3]] = []

        def collect(result: Any, meshes: Iterable[Any]) -> None:
            if result == physx_result.RESULT_VALID:
                hulls.extend(
                    [(float(point.x), float(point.y), float(point.z)) for point in mesh.vertices] for mesh in meshes
                )

        cooking.request_convex_collision_representation(
            stage_id=stage_id,
            collision_prim_id=physics_schema_tools.sdfPathToInt(str(path)),
            run_asynchronously=False,
            on_result=collect,
        )
        if not hulls or any(len(hull) < 4 for hull in hulls):
            raise ValueError(f"{path}: PhysX did not return valid convex collision geometry")
        print(f"[USD] {path}: exported {len(hulls)} PhysX convex hulls")
        return hulls

    return read


def export_robot(
    input_path: Path,
    output_path: Path,
    prim_path: str | None,
    *,
    use_physx: bool = False,
) -> None:
    gf = importlib.import_module("pxr.Gf")
    sdf = importlib.import_module("pxr.Sdf")
    usd = importlib.import_module("pxr.Usd")
    usd_geom = importlib.import_module("pxr.UsdGeom")
    usd_physics = importlib.import_module("pxr.UsdPhysics")
    usd_shade = importlib.import_module("pxr.UsdShade")
    usd_utils = importlib.import_module("pxr.UsdUtils")

    stage = usd.Stage.Open(str(input_path))
    if not stage:
        raise ValueError(f"could not open {input_path}")
    root = stage.GetPrimAtPath(prim_path) if prim_path else stage.GetDefaultPrim()
    if not root:
        raise ValueError("select a robot prim with --prim or author a USD default prim")
    if hasattr(stage, "GetCompositionErrors"):
        errors = stage.GetCompositionErrors()
    else:
        _, _, unresolved = usd_utils.ComputeAllDependencies(sdf.AssetPath(str(input_path)))
        errors = [path for path in unresolved if usd.Stage.IsSupportedFile(path)]
    if errors:
        raise ValueError(f"USD dependencies did not resolve: {errors[0]}")
    read_hulls = physx_hull_reader(stage) if use_physx else None
    up_axis = usd_geom.GetStageUpAxis(stage)
    cm = float(usd_geom.GetStageMetersPerUnit(stage)) * 100.0
    kg = float(usd_physics.GetStageKilogramsPerUnit(stage))
    if up_axis not in ("Y", "Z") or not math.isfinite(cm) or not math.isfinite(kg) or min(cm, kg) <= 0:
        raise ValueError("invalid USD axis or physical units")

    def mapped(value: Sequence[float], scale: float = 1.0) -> list[float]:
        x, y, z = float(value[0]), float(value[1]), float(value[2])
        return [x * scale, -y * scale, z * scale] if up_axis == "Z" else [x * scale, z * scale, y * scale]

    def rotation(quaternion: Any) -> list[float]:
        return [*mapped(quaternion.GetImaginary(), -1.0), float(quaternion.GetReal())]

    def joint_frame(
        position: Sequence[float],
        quaternion: Any,
        primary: Any,
        secondary: Any,
        angular: bool,
    ) -> dict[str, list[float]]:
        local = gf.Rotation(gf.Quatd(quaternion))
        return {
            "position": mapped(position, cm),
            "x": mapped(local.TransformDir(primary), -1.0 if angular else 1.0),
            "y": mapped(local.TransformDir(secondary)),
        }

    prims = list(usd.PrimRange(root, usd.TraverseInstanceProxies(usd.PrimDefaultPredicate)))
    bodies = {
        prim.GetPath(): prim
        for prim in prims
        if prim.HasAPI(usd_physics.RigidBodyAPI) and usd_physics.RigidBodyAPI(prim).GetRigidBodyEnabledAttr().Get()
    }
    if not bodies:
        raise ValueError(f"{root.GetPath()} has no enabled rigid bodies")
    joints: dict[Any, tuple[Any, dict[str, Any]]] = {}
    fixed_root: Any = None
    axes = {"X": gf.Vec3d(1, 0, 0), "Y": gf.Vec3d(0, 1, 0), "Z": gf.Vec3d(0, 0, 1)}
    for prim in prims:
        if not prim.IsA(usd_physics.Joint):
            continue
        joint = usd_physics.Joint(prim)
        if not joint.GetJointEnabledAttr().Get():
            continue
        parents, children = joint.GetBody0Rel().GetTargets(), joint.GetBody1Rel().GetTargets()
        kind = {
            "PhysicsRevoluteJoint": "revolute",
            "PhysicsPrismaticJoint": "prismatic",
            "PhysicsFixedJoint": "fixed",
        }.get(prim.GetTypeName())
        if kind == "fixed":
            break_limits = joint.GetBreakForceAttr().Get(), joint.GetBreakTorqueAttr().Get()
            if any(limit not in UNBREAKABLE_JOINT_LIMITS for limit in break_limits):
                raise ValueError(f"{prim.GetPath()}: breakable fixed joints are unsupported")
            if fixed_root is None and (not parents or not children):
                endpoint = parents or children
                if len(endpoint) == 1 and endpoint[0] in bodies:
                    fixed_root = endpoint[0]
                    continue
        if (
            kind is None
            or len(parents) != 1
            or len(children) != 1
            or parents[0] not in bodies
            or children[0] not in bodies
            or children[0] in joints
        ):
            raise ValueError(f"{prim.GetPath()}: unsupported joint or invalid body binding")
        schema = usd_physics.RevoluteJoint(prim) if kind == "revolute" else usd_physics.PrismaticJoint(prim)
        axis = schema.GetAxisAttr().Get() if kind != "fixed" else "X"
        primary, secondary = axes[axis], axes["Z" if axis == "Y" else "Y"]
        limits: list[float] | None = None
        if kind != "fixed":
            low = float(schema.GetLowerLimitAttr().Get())
            high = float(schema.GetUpperLimitAttr().Get())
            if math.isfinite(low) and math.isfinite(high):
                if low >= high or (kind == "revolute" and high - low >= 360.0):
                    raise ValueError(f"{prim.GetPath()}: unsupported finite joint range [{low}, {high}]")
                limit_scale = cm if kind == "prismatic" else 1.0
                limits = [low * limit_scale, high * limit_scale]
            elif low != -math.inf or high != math.inf:
                raise ValueError(f"{prim.GetPath()}: one-sided limits are unsupported")
        joints[children[0]] = (
            parents[0],
            {
                "name": prim.GetName(),
                "source": str(prim.GetPath()),
                "kind": kind,
                "limits": limits,
                "parent_frame": joint_frame(
                    joint.GetLocalPos0Attr().Get(),
                    joint.GetLocalRot0Attr().Get(),
                    primary,
                    secondary,
                    kind == "revolute",
                ),
                "child_frame": joint_frame(
                    joint.GetLocalPos1Attr().Get(),
                    joint.GetLocalRot1Attr().Get(),
                    primary,
                    secondary,
                    kind == "revolute",
                ),
                "collide": bool(joint.GetCollisionEnabledAttr().Get()),
            },
        )

    roots = bodies.keys() - joints.keys()
    if len(roots) != 1 or (fixed_root is not None and fixed_root not in roots):
        raise ValueError("the robot must form one connected rigid-body tree")
    root_body = next(iter(roots))
    ordered = [root_body]
    for parent in ordered:
        ordered.extend(body for body, joint_entry in joints.items() if joint_entry[0] == parent)
    if len(ordered) != len(bodies):
        raise ValueError("the robot contains a disconnected joint cycle")
    indices = {path: index for index, path in enumerate(ordered)}
    body_names_lower = [bodies[path].GetName().lower() for path in ordered]
    joint_names_lower = [str(data["name"]).lower() for _, data in joints.values()]
    if len(set(body_names_lower)) != len(body_names_lower) or len(set(joint_names_lower)) != len(joint_names_lower):
        raise ValueError("body and joint leaf names must be unique ignoring case")
    xforms = usd_geom.XformCache(usd.TimeCode.Default())
    world = {path: xforms.GetLocalToWorldTransform(bodies[path]) for path in ordered}
    for path, matrix in world.items():
        rigid = matrix.RemoveScaleShear()
        if any(abs(float(matrix[row][col]) - float(rigid[row][col])) > 1e-5 for row in range(3) for col in range(3)):
            raise ValueError(f"{path}: rigid body transform contains scale or shear")
    robot_inverse = world[root_body].GetInverse()
    report: list[dict[str, Any]] = []
    for path in ordered:
        prim = bodies[path]
        mass_api = usd_physics.MassAPI(prim)
        mass_value = float(mass_api.GetMassAttr().Get() or 0.0)
        inertia = mass_api.GetDiagonalInertiaAttr().Get()
        center = mass_api.GetCenterOfMassAttr().Get()
        axes_value = mass_api.GetPrincipalAxesAttr().Get()
        transform = world[path] * robot_inverse
        parent, joint_data = joints.get(path, (None, None))
        if joint_data is not None:
            joint_data["parent"] = indices[parent]
        shape_inertia = inertia is not None and all(
            math.isfinite(float(value)) and float(value) > 0 for value in inertia
        )
        resolved_center: list[float] | None
        if center is not None and all(math.isfinite(float(c)) for c in center):
            resolved_center = mapped(center, cm)
        elif mass_value > 0 and shape_inertia:
            resolved_center = [0.0, 0.0, 0.0]
        else:
            resolved_center = None
        report.append(
            {
                "name": prim.GetName(),
                "source": str(path),
                "position": mapped(transform.ExtractTranslation(), cm),
                "rotation": rotation(transform.ExtractRotationQuat()),
                "fixed": path == fixed_root or bool(usd_physics.RigidBodyAPI(prim).GetKinematicEnabledAttr().Get()),
                "mass": mass_value * kg if mass_value > 0 else None,
                "center": resolved_center,
                "inertia": [abs(value) * kg * cm * cm for value in mapped(inertia)] if shape_inertia else None,
                "principal": rotation(axes_value)
                if axes_value and axes_value.GetLength() > 0
                else [0.0, 0.0, 0.0, 1.0],
                "joint": joint_data,
                "colliders": [],
            }
        )

    def read_mesh(prim: Any) -> tuple[list[_Point3], list[_Face3]]:
        kind = prim.GetTypeName()
        if kind == "Mesh":
            shape = usd_geom.Mesh(prim)
            raw_points = shape.GetPointsAttr().Get()
            counts = shape.GetFaceVertexCountsAttr().Get()
            face_indices = list(shape.GetFaceVertexIndicesAttr().Get())
            holes = set(shape.GetHoleIndicesAttr().Get() or ())
            invert = shape.GetOrientationAttr().Get() == "leftHanded"
            faces: list[_Face3] = []
            offset = 0
            for face_idx, size in enumerate(counts):
                if face_idx not in holes:
                    for j in range(1, size - 1):
                        faces.append(
                            (
                                int(face_indices[offset]),
                                int(face_indices[offset + j + (1 if invert else 0)]),
                                int(face_indices[offset + j + (0 if invert else 1)]),
                            )
                        )
                offset += size
            return [(float(p[0]), float(p[1]), float(p[2])) for p in raw_points], faces
        if kind == "Cube":
            h = float(usd_geom.Cube(prim).GetSizeAttr().Get()) * 0.5
            return (
                [(x * h, y * h, z * h) for z in (-1.0, 1.0) for y in (-1.0, 1.0) for x in (-1.0, 1.0)],
                [
                    (0, 2, 1),
                    (1, 2, 3),
                    (4, 5, 6),
                    (5, 7, 6),
                    (0, 1, 4),
                    (1, 5, 4),
                    (2, 6, 3),
                    (3, 6, 7),
                    (0, 4, 2),
                    (2, 4, 6),
                    (1, 3, 5),
                    (3, 7, 5),
                ],
            )
        schema_cls = {
            "Sphere": usd_geom.Sphere,
            "Cylinder": usd_geom.Cylinder,
            "Capsule": usd_geom.Capsule,
            "Cone": usd_geom.Cone,
        }.get(kind)
        if schema_cls is None:
            raise ValueError(f"{prim.GetPath()}: unsupported geometry {kind}")
        geom = schema_cls(prim)
        radius = float(geom.GetRadiusAttr().Get())
        height = 0.0 if kind == "Sphere" else float(geom.GetHeightAttr().Get())
        axis = "Z" if kind == "Sphere" else str(geom.GetAxisAttr().Get())
        if kind in ("Sphere", "Capsule"):
            rings = [
                (
                    radius * math.cos(i * math.pi / 16.0),
                    radius * math.sin(i * math.pi / 16.0) + math.copysign(height * 0.5, i or 1),
                )
                for i in range(-8, 9)
            ]
            if kind == "Capsule":
                rings.insert(8, (radius, -height * 0.5))
        else:
            rings = [(radius, -height * 0.5), (0.0 if kind == "Cone" else radius, height * 0.5)]
        sides = 32
        points: list[_Point3] = []
        for width, z in rings:
            for side in range(sides):
                theta = 2.0 * math.pi * side / sides
                x, y = width * math.cos(theta), width * math.sin(theta)
                if axis == "X":
                    points.append((z, x, y))
                elif axis == "Y":
                    points.append((y, z, x))
                else:
                    points.append((x, y, z))
        faces = []
        for row in range(len(rings) - 1):
            for side in range(sides):
                a, b = row * sides + side, row * sides + (side + 1) % sides
                faces.append((a, b, a + sides))
                faces.append((b, b + sides, a + sides))
        top = (len(rings) - 1) * sides
        for i in range(1, sides - 1):
            faces.append((0, i + 1, i))
            faces.append((top, top + i, top + i + 1))
        return points, faces

    def read_color(prim: Any) -> list[float]:
        colors = usd_geom.Gprim(prim).GetDisplayColorAttr().Get()
        if colors:
            return [float(c) for c in colors[0]]
        material, _ = usd_shade.MaterialBindingAPI(prim).ComputeBoundMaterial()
        if material:
            for shader in material.GetPrim().GetChildren():
                for attr_name in ("inputs:diffuseColor", "inputs:diffuse_color_constant", "inputs:base_color"):
                    attr = shader.GetAttribute(attr_name)
                    value = attr.Get() if attr else None
                    if value is not None and hasattr(value, "__len__") and len(value) == 3:
                        return [float(c) for c in value]
        return [0.55, 0.58, 0.63]

    visuals: list[dict[str, Any]] = []
    for prim in prims:
        if not prim.IsA(usd_geom.Gprim):
            continue
        body = prim.GetPath()
        while body != root.GetPath() and body not in bodies:
            body = body.GetParentPath()
        if body not in bodies:
            raise ValueError(f"{prim.GetPath()}: geometry is not attached to a rigid body")
        collision = usd_physics.CollisionAPI(prim)
        is_collider = bool(collision and collision.GetCollisionEnabledAttr().Get())
        image = usd_geom.Imageable(prim)
        visible = image.ComputePurpose() in ("default", "render") and image.ComputeVisibility() != "invisible"
        if not is_collider and not visible:
            continue
        points, faces = read_mesh(prim)
        if len(points) < 3 or not faces:
            raise ValueError(f"{prim.GetPath()}: missing geometry")
        source_transform = xforms.GetLocalToWorldTransform(prim)
        if is_collider:
            local = source_transform * world[body].GetInverse()
            kind = str(prim.GetTypeName())
            shape: dict[str, Any] = {"source": str(prim.GetPath()), "kind": kind, "mode": "hull"}
            if kind in ("Cube", "Sphere", "Capsule"):
                basis = [local.TransformDir(axes[a]) for a in ("X", "Y", "Z")]
                scales = [float(b.GetLength()) for b in basis]
                orthogonal = min(scales) > 0 and all(
                    abs(float(gf.Dot(basis[i], basis[j]))) <= scales[i] * scales[j] * 1e-6
                    for i, j in ((0, 1), (0, 2), (1, 2))
                )
                center = mapped(local.ExtractTranslation(), cm)
                if not orthogonal:
                    raise ValueError(
                        f"{prim.GetPath()}: {kind} needs orthogonal axes and nonzero scale for UE collision"
                    )
                if kind == "Cube":
                    size = float(usd_geom.Cube(prim).GetSizeAttr().Get()) * cm
                    shape.update(
                        mode="box",
                        center=center,
                        size=[size * s for s in scales],
                        x=mapped(basis[0] / scales[0]),
                        y=mapped(basis[1] / scales[1]),
                    )
                else:
                    if not all(math.isclose(s, scales[0], rel_tol=1e-6) for s in scales):
                        raise ValueError(f"{prim.GetPath()}: {kind} needs uniform scale for UE collision")
                    scale = scales[0] * cm
                    if kind == "Sphere":
                        shape.update(
                            mode="sphere",
                            center=center,
                            radius=float(usd_geom.Sphere(prim).GetRadiusAttr().Get()) * scale,
                        )
                    else:
                        capsule = usd_geom.Capsule(prim)
                        spine = local.TransformDir(axes[str(capsule.GetAxisAttr().Get())]).GetNormalized()
                        shape.update(
                            mode="capsule",
                            center=center,
                            axis=mapped(spine),
                            radius=float(capsule.GetRadiusAttr().Get()) * scale,
                            length=float(capsule.GetHeightAttr().Get()) * scale,
                        )
            if kind == "Mesh":
                mesh_collision = usd_physics.MeshCollisionAPI(prim)
                approximation = mesh_collision.GetApproximationAttr().Get() if mesh_collision else "none"
                if read_hulls and approximation in ("convexHull", "convexDecomposition"):
                    shape["mode"] = "physx_hulls"
                    shape["hulls"] = [
                        [mapped(local.Transform(gf.Vec3d(*point)), cm) for point in hull]
                        for hull in read_hulls(prim.GetPath())
                    ]
                elif approximation in ("none", "convexDecomposition"):
                    shape["mode"] = "decomposition"
                elif approximation != "convexHull":
                    raise ValueError(f"{prim.GetPath()}: unsupported collision approximation {approximation}")
            if shape["mode"] in ("hull", "decomposition"):
                vertices = [mapped(local.Transform(gf.Vec3d(*point)), cm) for point in points]
                if shape["mode"] == "decomposition":
                    compact_verts, compact_faces = compact_geometry(
                        vertices, faces, flip=bool(local.GetDeterminant() < 0)
                    )
                    shape["points"] = compact_verts
                    shape["faces"] = compact_faces
                else:
                    shape["points"] = vertices
            report[indices[body]]["colliders"].append(shape)
        if visible:
            local = source_transform * robot_inverse
            # The stage reflection and Unreal's clockwise facing convention cancel.
            # A mirrored prim contributes an extra winding reversal.
            compact_verts, compact_faces = compact_geometry(
                (mapped(local.Transform(gf.Vec3d(*point)), cm) for point in points),
                faces,
                flip=bool(local.GetDeterminant() < 0),
            )
            visuals.append(
                {
                    "body": indices[body],
                    "source": str(prim.GetPath()),
                    "color": read_color(prim),
                    "points": compact_verts,
                    "faces": compact_faces,
                }
            )
    if not visuals:
        raise ValueError("missing robot visuals")
    if not any(body["colliders"] for body in report):
        raise ValueError("robot has no collision geometry")
    self_collision = True
    for prim in (root, bodies[root_body]):
        setting = prim.GetAttribute("physxArticulation:enabledSelfCollisions")
        if setting and setting.HasAuthoredValueOpinion():
            self_collision = bool(setting.Get())
            break
    output_path.write_text(
        json.dumps({"bodies": report, "visuals": visuals, "self_collision": self_collision}, allow_nan=False),
        encoding="utf-8",
    )


def export_from_environment(*, use_physx: bool = False) -> None:
    export_robot(
        Path(os.environ["UERL_USD_INPUT"]),
        Path(os.environ["UERL_USD_MANIFEST"]),
        os.environ.get("UERL_USD_PRIM") or None,
        use_physx=use_physx,
    )


if __name__ == "__main__":
    if "--physx" in sys.argv:
        isaac_app = importlib.import_module("isaaclab.app")
        app = isaac_app.AppLauncher(headless=True).app
        try:
            export_from_environment(use_physx=True)
        finally:
            app.close()
    else:
        export_from_environment()
