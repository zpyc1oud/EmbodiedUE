"""Import a complete Isaac Lab USD articulation as native UE 5.8 assets."""

from __future__ import annotations

import argparse
import importlib.util
import json
import math
import os
import re
import shutil
import subprocess
import sys
import urllib.parse
import urllib.request
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import Any

import numpy as np
from numpy.typing import NDArray

_REPO_ROOT = Path(__file__).resolve().parents[2]


def rotation_matrix(quaternion: list[float] | NDArray[np.float64]) -> NDArray[np.float64]:
    arr = np.asarray(quaternion, dtype=np.float64)
    x, y, z, w = arr / np.linalg.norm(arr)
    return np.array(
        [
            [1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
            [2 * (y * x + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
            [2 * (z * x - y * w), 2 * (z * y + x * w), 1 - 2 * (x * x + y * y)],
        ],
        dtype=np.float64,
    )


def rotation_quaternion(basis: NDArray[np.float64]) -> list[float]:
    # Compute the dominant quaternion component first, including at 180°.
    trace = float(np.trace(basis))
    squares = np.append(1.0 + 2.0 * np.diag(basis) - trace, 1.0 + trace)
    axis = int(np.argmax(squares))
    result = np.empty(4, dtype=np.float64)
    result[axis] = math.sqrt(float(squares[axis])) / 2.0
    scale = 4.0 * float(result[axis])
    if axis == 3:
        result[:3] = (basis[2, 1] - basis[1, 2], basis[0, 2] - basis[2, 0], basis[1, 0] - basis[0, 1])
        result[:3] /= scale
    else:
        j, k = (axis + 1) % 3, (axis + 2) % 3
        result[j] = (basis[j, axis] + basis[axis, j]) / scale
        result[k] = (basis[k, axis] + basis[axis, k]) / scale
        result[3] = (basis[k, j] - basis[j, k]) / scale
    return [float(v) for v in result]


def transform_local_geometry(
    record: dict[str, Any],
    rotation: NDArray[np.float64],
    translation: NDArray[np.float64],
) -> None:
    for key in ("position", "center", "points"):
        if key in record:
            record[key] = (np.asarray(record[key], dtype=np.float64) @ rotation.T + translation).tolist()
    for key in ("x", "y", "axis"):
        if key in record:
            record[key] = (rotation @ np.asarray(record[key], dtype=np.float64)).tolist()
    if "hulls" in record:
        record["hulls"] = [
            (np.asarray(hull, dtype=np.float64) @ rotation.T + translation).tolist() for hull in record["hulls"]
        ]


def consolidate_fixed_links(manifest: dict[str, Any]) -> None:
    """Move eligible fixed links into owning rigid bodies without changing rest geometry."""
    bodies: list[dict[str, Any]] = manifest["bodies"]
    positions = np.array([body["position"] for body in bodies], dtype=np.float64)
    rotations = [rotation_matrix(body["rotation"]) for body in bodies]
    authored_mass = [all(body[key] is not None for key in ("mass", "center", "inertia")) for body in bodies]
    owners = list(range(len(bodies)))
    merged: list[dict[str, str]] = []
    retained: list[dict[str, str]] = []
    for child, body in enumerate(bodies):
        joint = body["joint"]
        if joint is None or joint["kind"] != "fixed":
            continue
        parent = int(joint["parent"])
        owner = owners[parent]
        parent_frame, child_frame = joint["parent_frame"], joint["child_frame"]
        anchor_delta = (
            positions[parent]
            + rotations[parent] @ np.asarray(parent_frame["position"], dtype=np.float64)
            - positions[child]
            - rotations[child] @ np.asarray(child_frame["position"], dtype=np.float64)
        )
        if manifest["self_collision"]:
            reason = "self-collision between source links is enabled"
        elif body["fixed"] and not bodies[owner]["fixed"]:
            reason = "a kinematic child has a simulated owner"
        elif not (authored_mass[owner] and authored_mass[child]):
            reason = "the links lack complete authored mass properties"
        elif float(np.linalg.norm(anchor_delta)) > 0.001 or any(
            float(
                np.linalg.norm(
                    rotations[parent] @ np.asarray(parent_frame[key], dtype=np.float64)
                    - rotations[child] @ np.asarray(child_frame[key], dtype=np.float64)
                )
            )
            > 1e-4
            for key in ("x", "y")
        ):
            reason = "the fixed joint frames disagree at rest"
        else:
            owners[child] = owner
            merged.append({"source": str(body["source"]), "body": str(bodies[owner]["name"])})
            continue
        retained.append({"source": str(body["source"]), "reason": reason})
    manifest["fixed_link_merges"] = merged
    manifest["retained_fixed_links"] = retained
    if not merged:
        return

    def relative(index: int, owner: int) -> tuple[NDArray[np.float64], NDArray[np.float64]]:
        inverse = rotations[owner].T
        return inverse @ rotations[index], inverse @ (positions[index] - positions[owner])

    compounds: dict[int, list[int]] = {}
    for index, owner in enumerate(owners):
        compounds.setdefault(owner, []).append(index)
    identity = np.eye(3, dtype=np.float64)
    for owner, members in compounds.items():
        if len(members) == 1:
            continue
        pieces: list[tuple[float, NDArray[np.float64], NDArray[np.float64]]] = []
        for index in members:
            body = bodies[index]
            rot, trans = relative(index, owner)
            axes = rot @ rotation_matrix(body["principal"])
            pieces.append(
                (
                    float(body["mass"]),
                    rot @ np.asarray(body["center"], dtype=np.float64) + trans,
                    axes @ np.diag(np.asarray(body["inertia"], dtype=np.float64)) @ axes.T,
                )
            )
            if index != owner:
                for collider in body["colliders"]:
                    transform_local_geometry(collider, rot, trans)
                    bodies[owner]["colliders"].append(collider)
        total_mass = sum(weight for weight, _, _ in pieces)
        center = sum((weight * location for weight, location, _ in pieces), np.zeros(3, dtype=np.float64)) / total_mass
        inertia = np.zeros((3, 3), dtype=np.float64)
        for weight, location, tensor in pieces:
            delta = location - center
            inertia += tensor + weight * ((delta @ delta) * identity - np.outer(delta, delta))
        moments, axes = np.linalg.eigh(inertia)
        if float(np.linalg.det(axes)) < 0.0:
            axes[:, -1] *= -1.0
        bodies[owner].update(
            mass=float(total_mass),
            center=[float(v) for v in center],
            inertia=[float(v) for v in moments],
            principal=rotation_quaternion(axes),
        )

    indices = {old: new for new, old in enumerate(compounds)}
    for index in compounds:
        joint = bodies[index]["joint"]
        if joint is not None:
            parent = int(joint["parent"])
            owner = owners[parent]
            if parent != owner:
                transform_local_geometry(joint["parent_frame"], *relative(parent, owner))
            joint["parent"] = indices[owner]
    for visual in manifest["visuals"]:
        # Visual vertices are already in robot space.
        visual["body"] = indices[owners[int(visual["body"])]]
    manifest["bodies"] = [bodies[index] for index in compounds]


def build_kinegen_summary(manifest: dict[str, Any], *, dest: str, name: str) -> dict[str, Any]:
    """Build a compact JSON summary with UE joint midpoints (q_ue = q_usd - midpoint_rad)."""
    bodies: list[dict[str, Any]] = manifest["bodies"]
    body_names = [str(body["name"]) for body in bodies]
    joints_summary: list[dict[str, Any]] = []
    for body in bodies:
        joint = body["joint"]
        if joint is None or joint["kind"] == "fixed":
            continue
        parent_idx = int(joint["parent"])
        raw_limits = joint.get("limits")
        limits_deg: list[float] | None = None
        midpoint_deg: float | None = None
        midpoint_rad: float | None = None
        half_range_deg: float | None = None
        if raw_limits is not None:
            low = float(raw_limits[0])
            high = float(raw_limits[1])
            limits_deg = [low, high]
            midpoint_deg = 0.5 * (low + high)
            half_range_deg = 0.5 * (high - low)
            if joint["kind"] == "revolute":
                midpoint_rad = math.radians(midpoint_deg)
        joints_summary.append(
            {
                "name": str(joint["name"]),
                "kind": str(joint["kind"]),
                "parent": body_names[parent_idx],
                "child": str(body["name"]),
                "limits_deg": limits_deg,
                "midpoint_deg": midpoint_deg,
                "midpoint_rad": midpoint_rad,
                "half_range_deg": half_range_deg,
            }
        )
    total_mass_kg = sum(float(b["mass"]) for b in bodies if b.get("mass") is not None)
    clean_dest = dest.rstrip("/")
    return {
        "name": name,
        "dest": clean_dest,
        "asset_path": f"{clean_dest}/SK_{name}.SK_{name}",
        "self_collision": bool(manifest.get("self_collision", True)),
        "body_count": len(body_names),
        "joint_count": len(joints_summary),
        "body_names": body_names,
        "joints": joints_summary,
        "fixed_link_merges": manifest.get("fixed_link_merges", []),
        "retained_fixed_links": manifest.get("retained_fixed_links", []),
        "total_mass_kg": round(total_mass_kg, 6),
    }


def _resolve_default_host() -> tuple[Path | None, Path | None]:
    import tomllib

    project = _REPO_ROOT / "engine" / "UERLHost.uproject"
    ue_root = os.environ.get("UE_ROOT")
    if ue_root:
        editor = Path(ue_root) / "Engine/Binaries/Win64/UnrealEditor-Cmd.exe"
        if editor.is_file():
            return editor, project if project.is_file() else None

    config_path = _REPO_ROOT / ".kinegen.toml"
    config = tomllib.loads(config_path.read_text(encoding="utf-8")) if config_path.is_file() else {}
    host = config.get("host", config)
    if not project.is_file() and "project" in host:
        project = Path(host["project"])
    editor_path = None
    if "ue_executable" in host:
        editor_path = Path(host["ue_executable"])
    elif "ue_root" in host:
        editor_path = Path(host["ue_root"]) / "Engine/Binaries/Win64/UnrealEditor-Cmd.exe"
    return editor_path, project if project.is_file() else None


def _download_usd(url: str, target_dir: Path) -> Path:
    parsed = urllib.parse.urlparse(url)
    filename = Path(parsed.path).name or "robot.usd"
    target_dir.mkdir(parents=True, exist_ok=True)
    target = target_dir / filename
    if not target.is_file():
        print(f"[USD] downloading {url} -> {target}", flush=True)
        with urllib.request.urlopen(url, timeout=120) as response, target.open("wb") as handle:
            shutil.copyfileobj(response, handle)
    return target


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--usd", required=True, help="Local USD path or http(s) URL to a self-contained USD file")
    parser.add_argument("--project", type=Path, help="Built UE project with UERLEngine (defaults from repo/config)")
    parser.add_argument(
        "--ue-executable", type=Path, help="UE 5.8 UnrealEditor-Cmd.exe (defaults from UE_ROOT/.kinegen.toml)"
    )
    parser.add_argument("--dest", required=True, help="Content Browser folder under /Game/")
    parser.add_argument("--name", help="Asset name suffix. Defaults to the USD file stem")
    parser.add_argument("--prim", help="Robot prim path. Defaults to the USD stage default prim")
    parser.add_argument("--isaac-python", type=Path, help="Isaac Lab Python executable for exporting PhysX hulls")
    parser.add_argument("--usd-python", type=Path, help="Python executable with OpenUSD (pxr) installed")
    parser.add_argument(
        "--disable-self-collision",
        action="store_true",
        help="Disable self-collision on the imported PhysicsAsset (matches Isaac Lab enabled_self_collisions=False)",
    )
    parser.add_argument("--report-dir", type=Path, help="Keep the extracted manifest, summary, and UE logs here")
    args = parser.parse_args(argv)

    default_editor, default_project = _resolve_default_host()
    editor_path = args.ue_executable or default_editor
    project_path = args.project or default_project
    if editor_path is None or not editor_path.resolve().is_file():
        parser.error("UE executable not found; pass --ue-executable or set UE_ROOT / .kinegen.toml")
    if project_path is None or not project_path.resolve().is_file():
        parser.error("UE project not found; pass --project or run from repository root")
    editor = editor_path.resolve()
    project = project_path.resolve()

    isaac_python = args.isaac_python.resolve() if args.isaac_python else None
    if isaac_python and not isaac_python.is_file():
        parser.error(f"Isaac Lab Python executable not found: {isaac_python}")
    usd_python = args.usd_python.resolve() if args.usd_python else None
    if usd_python and not usd_python.is_file():
        parser.error(f"USD Python executable not found: {usd_python}")

    raw_usd = args.usd
    is_url = raw_usd.startswith(("http://", "https://"))
    stem = Path(urllib.parse.urlparse(raw_usd).path).stem if is_url else Path(raw_usd).stem
    name = args.name or re.sub(r"[^A-Za-z0-9_]", "_", stem)
    if not re.fullmatch(r"[A-Za-z0-9_]+", name):
        parser.error("the asset name can contain letters, digits and underscores")
    destination = args.dest.rstrip("/")
    if not destination.startswith("/Game/"):
        parser.error("--dest must name a project folder under /Game/")

    extractor = Path(__file__).with_name("isaac_usd_manifest.py").resolve()
    common = [
        str(editor),
        str(project),
        "-unattended",
        "-nullrhi",
        "-nosound",
        "-nop4",
        "-stdout",
        "-FullStdOutLogOutput",
    ]
    with TemporaryDirectory(prefix="uerl-usd-") as temp_dir:
        reports = args.report_dir.resolve() if args.report_dir else Path(temp_dir)
        reports.mkdir(parents=True, exist_ok=True)
        manifest = reports / f"{name}.manifest.json"
        if manifest.exists():
            parser.error(f"choose a new report directory or name, manifest already exists: {manifest}")
        source = _download_usd(raw_usd, reports / "source") if is_url else Path(raw_usd).resolve()
        if not source.is_file():
            parser.error(f"file not found: {source}")

        extracted = Path(temp_dir) / "source.json"
        env = {
            **os.environ,
            "UERL_USD_INPUT": str(source),
            "UERL_USD_MANIFEST": str(extracted),
            "UERL_USD_PRIM": args.prim or "",
        }
        export_log = reports / f"{name}.export.log"
        uv_bin = shutil.which("uv")
        if isaac_python is not None:
            export_cmd = [str(isaac_python), "-u", str(extractor), "--physx"]
        elif usd_python is not None:
            export_cmd = [str(usd_python), "-u", str(extractor)]
        elif importlib.util.find_spec("pxr") is not None:
            export_cmd = [sys.executable, "-u", str(extractor)]
        elif uv_bin is not None:
            export_cmd = [uv_bin, "run", "--with", "usd-core", "python", "-u", str(extractor)]
        else:
            export_cmd = [*common, "-run=pythonscript", f"-script={extractor}", f"-abslog={export_log}"]

        if "-run=pythonscript" in export_cmd:
            exported = subprocess.run(export_cmd, env=env, check=False)
        else:
            with export_log.open("w", encoding="utf-8") as log:
                exported = subprocess.run(export_cmd, env=env, stdout=log, stderr=subprocess.STDOUT, check=False)

        if exported.returncode or not extracted.is_file():
            print(f"[FAIL] USD extraction failed (rc={exported.returncode}). See {export_log}")
            return 1

        data: dict[str, Any] = json.loads(extracted.read_text(encoding="utf-8"))
        if args.disable_self_collision:
            data["self_collision"] = False
        consolidate_fixed_links(data)
        missing_physics = [
            str(body["name"])
            for body in data["bodies"]
            if not body["fixed"] and not body["colliders"] and (body.get("mass") is None or body.get("inertia") is None)
        ]
        if missing_physics:
            print(
                f"[FAIL] simulated bodies lack both colliders and authored mass/inertia: {missing_physics}",
                flush=True,
            )
            return 1
        for link in data["fixed_link_merges"]:
            print(f"[USD] fixed link {link['source']} -> {link['body']}", flush=True)
        for link in data["retained_fixed_links"]:
            print(f"[USD] retained {link['source']}: {link['reason']}", flush=True)
        manifest.write_text(json.dumps(data, allow_nan=False), encoding="utf-8")

        summary = build_kinegen_summary(data, dest=destination, name=name)
        summary_path = reports / f"{name}.kinegen_summary.json"
        summary_path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
        print(
            f"[USD] summary={summary_path} bodies={summary['body_count']} "
            f"joints={summary['joint_count']} mass_kg={summary['total_mass_kg']}",
            flush=True,
        )

        import_args = [
            *common,
            "-run=UERLRobotImport",
            f"-manifest={manifest}",
            f"-dest={destination}",
            f"-name={name}",
        ]
        imported = subprocess.run([*import_args, f"-abslog={reports / f'{name}.import.log'}"], check=False)
        if imported.returncode:
            return imported.returncode
        return subprocess.run(
            [*import_args, "-verify", f"-abslog={reports / f'{name}.verify.log'}"],
            check=False,
        ).returncode


if __name__ == "__main__":
    raise SystemExit(main())
