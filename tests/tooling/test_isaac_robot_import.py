from __future__ import annotations

import math
from typing import Any

import numpy as np
import pytest

from scripts.import_tools.import_isaac_robot import build_kinegen_summary, consolidate_fixed_links
from scripts.import_tools.isaac_usd_manifest import compact_geometry


@pytest.mark.parametrize(("flip", "triangle"), [(False, [0, 1, 2]), (True, [0, 2, 1])])
def test_compact_geometry_preserves_winding_after_merging_coincident_vertices(flip: bool, triangle: list[int]) -> None:
    a = (0.0, 0.0, 0.0)
    b = (1.0, 0.0, 0.0)
    c = (0.0, 1.0, 0.0)

    vertices, faces = compact_geometry([a, b, c, a], [(3, 1, 2), (0, 1, 3)], flip)

    assert vertices == [a, b, c]
    assert faces == [triangle]


def robot_with_fixed_mount() -> dict[str, Any]:
    root: dict[str, Any] = {
        "name": "base",
        "source": "/Robot/base",
        "position": [0, 0, 0],
        "rotation": [0, 0, 0, 1],
        "fixed": False,
        "mass": 3,
        "center": [0, 0, 0],
        "principal": [0, 0, 0, 1],
        "inertia": [2, 3, 4],
        "joint": None,
        "colliders": [],
    }
    mount: dict[str, Any] = {
        **root,
        "name": "mount",
        "source": "/Robot/mount",
        "position": [10, 0, 0],
        "rotation": [0, 0, math.sqrt(0.5), math.sqrt(0.5)],
        "mass": 1,
        "center": [1, 0, 0],
        "inertia": [5, 6, 7],
        "joint": {
            "name": "mount_fixed",
            "kind": "fixed",
            "parent": 0,
            "parent_frame": {"position": [10, 0, 0], "x": [0, 1, 0], "y": [-1, 0, 0]},
            "child_frame": {"position": [0, 0, 0], "x": [1, 0, 0], "y": [0, 1, 0]},
        },
        "colliders": [
            {
                "mode": "box",
                "source": "/Robot/mount/cube",
                "center": [1, 0, 0],
                "size": [2, 3, 4],
                "x": [1, 0, 0],
                "y": [0, 1, 0],
            },
            {"mode": "sphere", "source": "/Robot/mount/sphere", "center": [-1, 0, 0], "radius": 2},
            {
                "mode": "capsule",
                "source": "/Robot/mount/capsule",
                "center": [0, 1, 0],
                "axis": [0, 1, 0],
                "radius": 1,
                "length": 3,
            },
            {
                "mode": "hull",
                "source": "/Robot/mount/hull",
                "points": [[0, 0, 0], [1, 0, 0], [0, 2, 0], [0, 0, 3]],
            },
            {
                "mode": "physx_hulls",
                "source": "/Robot/mount/hulls",
                "hulls": [
                    [[0, 0, 0], [1, 0, 0], [0, 2, 0], [0, 0, 3]],
                    [[0, 0, 2], [1, 0, 2], [0, 2, 2], [0, 0, 4]],
                ],
            },
        ],
    }
    slider: dict[str, Any] = {
        **root,
        "name": "slider",
        "source": "/Robot/slider",
        "position": [8, 1, 3],
        "joint": {
            "name": "slider_joint",
            "kind": "prismatic",
            "parent": 1,
            "limits": [-3, 5],
            "parent_frame": {"position": [1, 2, 3], "x": [1, 0, 0], "y": [0, 1, 0]},
            "child_frame": {"position": [0, 0, 0], "x": [0, 1, 0], "y": [-1, 0, 0]},
        },
    }
    return {
        "bodies": [root, mount, slider],
        "self_collision": False,
        "visuals": [{"body": 1, "points": [[10, 0, 0], [10, 1, 0], [10, 0, 1]]}],
    }


def test_fixed_mount_merge_preserves_native_shapes_joint_frame_and_mass_tensor() -> None:
    manifest = robot_with_fixed_mount()
    manifest["bodies"][0]["fixed"] = True
    consolidate_fixed_links(manifest)

    assert manifest["fixed_link_merges"] == [{"source": "/Robot/mount", "body": "base"}]
    base, slider = manifest["bodies"]
    assert base["fixed"] and base["joint"] is None
    assert base["mass"] == 4
    assert base["center"] == pytest.approx([2.5, 0.25, 0])
    x, y, z, w = base["principal"]
    vector = np.array([x, y, z])
    axes = np.array([axis + 2 * np.cross(vector, np.cross(vector, axis) + w * axis) for axis in np.eye(3)]).T
    np.testing.assert_allclose(
        axes @ np.diag(base["inertia"]) @ axes.T,
        [[8.75, -7.5, 0], [-7.5, 83, 0], [0, 0, 86.75]],
        atol=1e-10,
    )

    box, sphere, capsule, hull, hulls = base["colliders"]
    assert box["source"] == "/Robot/mount/cube"
    assert box["size"] == [2, 3, 4]
    assert box["center"] == pytest.approx([10, 1, 0])
    assert box["y"] == pytest.approx([-1, 0, 0])
    assert sphere["center"] == pytest.approx([10, -1, 0])
    assert capsule["center"] == pytest.approx([9, 0, 0])
    assert capsule["axis"] == pytest.approx([-1, 0, 0])
    assert hull["points"][2] == pytest.approx([8, 0, 0])
    assert len(hulls["hulls"]) == 2 and hulls["hulls"][1][2] == pytest.approx([8, 0, 2])
    assert slider["joint"]["parent"] == 0
    assert slider["joint"]["limits"] == [-3, 5]
    assert slider["joint"]["parent_frame"]["position"] == pytest.approx([8, 1, 3])
    assert slider["joint"]["parent_frame"]["x"] == pytest.approx([0, 1, 0])
    assert manifest["visuals"] == [{"body": 0, "points": [[10, 0, 0], [10, 1, 0], [10, 0, 1]]}]


@pytest.mark.parametrize("reason", ["self_collision", "missing_mass", "different_rest", "kinematic_child"])
def test_semantically_incompatible_fixed_mount_keeps_its_constraint(reason: str) -> None:
    manifest = robot_with_fixed_mount()
    mount = manifest["bodies"][1]
    if reason == "self_collision":
        manifest["self_collision"] = True
    elif reason == "missing_mass":
        mount["inertia"] = None
    elif reason == "different_rest":
        mount["position"][0] += 1
    else:
        mount["fixed"] = True
    consolidate_fixed_links(manifest)

    assert manifest["fixed_link_merges"] == []
    assert manifest["retained_fixed_links"][0]["source"] == "/Robot/mount"
    assert len(manifest["bodies"]) == 3
    assert manifest["bodies"][2]["joint"]["parent"] == 1


def test_build_kinegen_summary_computes_joint_midpoints_and_mass() -> None:
    manifest: dict[str, Any] = {
        "self_collision": False,
        "bodies": [
            {"name": "pelvis", "mass": 4.5, "joint": None},
            {
                "name": "thigh",
                "mass": 2.25,
                "joint": {"name": "hip_pitch", "kind": "revolute", "parent": 0, "limits": [-90.0, 30.0]},
            },
            {
                "name": "sensor",
                "mass": 0.5,
                "joint": {"name": "sensor_fixed", "kind": "fixed", "parent": 0, "limits": None},
            },
        ],
    }
    summary = build_kinegen_summary(manifest, dest="/Game/Robots/TestBot/", name="TestBot")

    assert summary["asset_path"] == "/Game/Robots/TestBot/SK_TestBot.SK_TestBot"
    assert summary["body_names"] == ["pelvis", "thigh", "sensor"]
    assert summary["body_count"] == 3
    assert summary["joint_count"] == 1
    assert summary["total_mass_kg"] == pytest.approx(7.25)
    joint = summary["joints"][0]
    assert joint["name"] == "hip_pitch"
    assert joint["parent"] == "pelvis"
    assert joint["child"] == "thigh"
    assert joint["limits_deg"] == [-90.0, 30.0]
    assert joint["midpoint_deg"] == pytest.approx(-30.0)
    assert joint["midpoint_rad"] == pytest.approx(math.radians(-30.0))
    assert joint["half_range_deg"] == pytest.approx(60.0)


def test_minimal_collider_body_with_authored_inertia_consolidates_and_summarizes() -> None:
    manifest = robot_with_fixed_mount()
    # Keep collider on slider only; root and mount retain complete authored mass+inertia.
    manifest["bodies"][1]["colliders"] = []
    manifest["bodies"][2]["colliders"] = [
        {"mode": "sphere", "source": "/Robot/slider/sphere", "center": [0, 0, 0], "radius": 1}
    ]
    consolidate_fixed_links(manifest)
    summary = build_kinegen_summary(manifest, dest="/Game/Robots/Minimal", name="Minimal")
    assert summary["body_count"] == 2
    assert summary["joint_count"] == 1
    assert summary["total_mass_kg"] == pytest.approx(7.0)


def test_fixed_link_with_default_origin_com_merges_when_self_collision_disabled() -> None:
    manifest = robot_with_fixed_mount()
    manifest["self_collision"] = False
    manifest["bodies"][1]["center"] = [0.0, 0.0, 0.0]
    consolidate_fixed_links(manifest)
    assert manifest["fixed_link_merges"] == [{"source": "/Robot/mount", "body": "base"}]
    assert manifest["retained_fixed_links"] == []
    assert len(manifest["bodies"]) == 2
