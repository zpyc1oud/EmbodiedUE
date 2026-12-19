from __future__ import annotations

import struct
from pathlib import Path

import onnx
import pytest

from tests.python.builders import build_sample_observation_plan, build_sample_policy_artifact, build_tiny_mlp_onnx
from uerl.core.mdp.plan import PLAN_VERSION, ObservationPlan, PlanOp
from uerl.errors import ConfigError
from uerl.policy.artifact import (
    ARTIFACT_FORMAT_VERSION,
    CONTROL_COORDINATE_FRAME,
    SUPPORTED_CONTROL_UNITS,
    ArtifactTiming,
    ControlChannelSpec,
    ControlInterface,
    LocomotionMapping,
    PolicyArtifact,
    RobotRuntime,
)

_PARITY_DIR = Path(__file__).resolve().parents[2] / "parity" / "cases" / "artifact"
_CORPUS_PATH = _PARITY_DIR / "tiny_mlp.uerlpol"


def test_write_read_round_trip_is_bitwise_equal(tmp_path: Path) -> None:

    original = build_sample_policy_artifact()
    path = tmp_path / "policy.uerlpol"
    second = tmp_path / "policy_rewritten.uerlpol"

    original.write(path)
    restored = PolicyArtifact.read(path)
    restored.write(second)

    assert restored.format_version == original.format_version
    assert restored.task_id == original.task_id
    assert restored.robot_id == original.robot_id
    assert restored.observation_plan == original.observation_plan
    assert restored.action_plan == original.action_plan
    assert restored.robot_runtime == original.robot_runtime
    assert restored.control_interface == original.control_interface
    assert restored.timing == original.timing
    assert restored.metadata == original.metadata
    assert restored.onnx == original.onnx
    assert restored.onnx is not original.onnx
    assert path.read_bytes() == second.read_bytes()


def test_validate_detects_width_mismatches() -> None:

    obs_mismatch = build_sample_policy_artifact(obs_width=4, act_width=2, onnx_bytes=build_tiny_mlp_onnx(8, 2))
    act_mismatch = build_sample_policy_artifact(obs_width=4, act_width=2, onnx_bytes=build_tiny_mlp_onnx(4, 3))

    with pytest.raises(ConfigError) as obs_info:
        obs_mismatch.validate()
    assert obs_info.value.code == "ARTIFACT_OBS_WIDTH_MISMATCH"

    with pytest.raises(ConfigError) as act_info:
        act_mismatch.validate()
    assert act_info.value.code == "ARTIFACT_ACTION_WIDTH_MISMATCH"


def test_corrupt_containers_do_not_produce_instances(tmp_path: Path) -> None:

    good = build_sample_policy_artifact()
    good_path = tmp_path / "good.uerlpol"
    good.write(good_path)
    good_bytes = good_path.read_bytes()

    cases: list[tuple[str, bytes, str]] = []

    bad_magic = bytearray(good_bytes)
    bad_magic[0:8] = b"BADMAGIC"
    cases.append(("bad_magic", bytes(bad_magic), "ARTIFACT_BAD_MAGIC"))

    bad_version = bytearray(good_bytes)
    struct.pack_into("<I", bad_version, 8, ARTIFACT_FORMAT_VERSION + 1)
    cases.append(("bad_version", bytes(bad_version), "ARTIFACT_VERSION_MISMATCH"))

    json_length = struct.unpack_from("<I", good_bytes, 12)[0]
    onnx_len_offset = 16 + json_length
    oob = bytearray(good_bytes)
    struct.pack_into("<Q", oob, onnx_len_offset, len(good_bytes) + 1000)
    cases.append(("onnx_oob", bytes(oob), "ARTIFACT_ONNX_LENGTH_OOB"))

    truncated = good_bytes[: 16 + max(1, json_length // 2)]
    cases.append(("json_truncated", truncated, "ARTIFACT_JSON_TRUNCATED"))

    for label, payload, code in cases:
        path = tmp_path / f"{label}.uerlpol"
        path.write_bytes(payload)
        with pytest.raises(ConfigError) as exc_info:
            PolicyArtifact.read(path)
        assert exc_info.value.code == code, label


def test_rejects_non_onnx_bytes(tmp_path: Path) -> None:

    artifact = build_sample_policy_artifact()
    path = tmp_path / "fake_onnx.uerlpol"
    artifact.write(path)
    data = bytearray(path.read_bytes())
    json_length = struct.unpack_from("<I", data, 12)[0]
    onnx_len_offset = 16 + json_length
    onnx_start = onnx_len_offset + 8
    fake = b"not-a-real-onnx-model" + b"\x00" * 32
    struct.pack_into("<Q", data, onnx_len_offset, len(fake))
    data = data[:onnx_start] + fake
    path.write_bytes(bytes(data))

    with pytest.raises(ConfigError) as exc_info:
        PolicyArtifact.read(path)
    assert exc_info.value.code == "ARTIFACT_ONNX_INVALID"


def test_artifact_has_no_architecture_or_weight_fields() -> None:

    artifact = build_sample_policy_artifact()
    payload = artifact._json_payload()
    assert "architecture" not in payload
    assert "layers" not in payload
    assert "weights" not in payload
    assert "activation" not in payload
    assert "mean" not in payload
    assert "std" not in payload
    assert "epsilon" not in payload
    assert set(payload) == {
        "task_id",
        "robot_id",
        "observation_plan",
        "action_plan",
        "action_columns",
        "robot_runtime",
        "control_interface",
        "timing",
        "metadata",
        "input_contract",
    }
    assert set(payload["robot_runtime"]) == {"actuators"}
    assert set(payload["robot_runtime"]["actuators"][0]) == {
        "index",
        "coordinate",
        "axis",
        "target_mode",
        "unit",
        "joint",
        "stiffness",
        "damping",
        "effort_limit",
        "default_position",
    }
    assert set(payload["metadata"]) == {"run_hash", "git_identity"}


def test_matching_artifact_passes_validate() -> None:

    artifact = build_sample_policy_artifact(obs_width=4, act_width=2)
    artifact.validate()


def test_artifact_timing_rejects_missing_or_invalid_values() -> None:

    artifact = build_sample_policy_artifact()
    payload = artifact._json_payload()
    payload.pop("timing")
    with pytest.raises(ConfigError) as missing:
        PolicyArtifact.from_bytes(_rewrite_json_payload(artifact, payload))
    assert missing.value.code == "ARTIFACT_MISSING_FIELD"

    with pytest.raises(ConfigError) as invalid:
        ArtifactTiming(0.005, 7, 1)
    assert invalid.value.code == "ARTIFACT_TIMING_INVALID"


@pytest.mark.parametrize(
    "values",
    [
        (float("nan"), 1, 1),
        (0.0, 1, 1),
        (0.005, 0, 1),
        (0.005, 1, 2**31),
    ],
)
def test_artifact_timing_rejects_non_finite_or_bad_endpoints(values: tuple[float, int, int]) -> None:

    with pytest.raises(ConfigError, match="timing"):
        ArtifactTiming(*values)


def _rewrite_json_payload(artifact: PolicyArtifact, payload: dict[str, object]) -> bytes:

    import struct

    from uerl.core.config.canonical import canonical_json

    json_bytes = canonical_json(payload).encode("utf-8")
    return (
        struct.pack("<8sII", b"UERLPOL\x00", ARTIFACT_FORMAT_VERSION, len(json_bytes))
        + json_bytes
        + struct.pack("<Q", len(artifact.onnx))
        + artifact.onnx
    )


def _observation_plan_with_command(channel: str, cmd_width: int, total_width: int = 4) -> ObservationPlan:
    select_width = total_width - cmd_width
    ops: list[PlanOp] = [
        PlanOp(
            op="command",
            inputs=(),
            output="cmd",
            width=cmd_width,
            params={"channel": channel, "width": cmd_width},
        )
    ]
    members = ["cmd"]
    if select_width > 0:
        ops.append(
            PlanOp(
                op="select",
                inputs=(),
                output="joint",
                width=select_width,
                params={"field": "robot.joint.left_c1.joint_position"},
            )
        )
        members.append("joint")
    return ObservationPlan(
        state_requirements=("robot.joint.left_c1.joint_position",) if select_width > 0 else (),
        ops=tuple(ops),
        groups={"policy": tuple(members)},
        group_widths={"policy": total_width},
        plan_version=PLAN_VERSION,
    )


def test_artifact_control_interface_round_trips_planar_and_custom(tmp_path: Path) -> None:

    assert CONTROL_COORDINATE_FRAME == "ue_left_handed_z_up"
    assert SUPPORTED_CONTROL_UNITS == frozenset({"m/s", "rad/s", "m", "rad", "scalar"})

    planar_3dof = ControlInterface(
        kind="planar_locomotion",
        channels=(
            ControlChannelSpec(
                name="velocity",
                width=3,
                default_values=(0.0, 0.0, 0.0),
                recommended_min=(-0.5, -0.3, -1.0),
                recommended_max=(0.5, 0.3, 1.0),
                units=("m/s", "m/s", "rad/s"),
            ),
        ),
        locomotion=LocomotionMapping(
            channel="velocity",
            forward_index=0,
            yaw_rate_index=2,
            lateral_index=1,
        ),
    )
    planar_2dof = ControlInterface(
        kind="planar_locomotion",
        channels=(
            ControlChannelSpec(
                name="velocity",
                width=2,
                default_values=(0.0, 0.0),
                recommended_min=(-0.5, -1.0),
                recommended_max=(0.5, 1.0),
                units=("m/s", "rad/s"),
            ),
        ),
        locomotion=LocomotionMapping(
            channel="velocity",
            forward_index=0,
            yaw_rate_index=1,
            lateral_index=None,
        ),
    )
    custom_empty = ControlInterface(kind="custom", channels=())

    cases = [
        ("planar_3dof", planar_3dof, _observation_plan_with_command("velocity", 3, total_width=4)),
        ("planar_2dof", planar_2dof, _observation_plan_with_command("velocity", 2, total_width=4)),
        ("custom_empty", custom_empty, build_sample_observation_plan(4)),
    ]
    for label, ci, obs_plan in cases:
        original = build_sample_policy_artifact(
            obs_width=4, act_width=2, control_interface=ci, observation_plan=obs_plan
        )
        path = tmp_path / f"{label}.uerlpol"
        original.write(path)
        restored = PolicyArtifact.read(path)
        restored.validate()
        assert restored.control_interface == original.control_interface, label
        assert restored._json_payload()["control_interface"] == original._json_payload()["control_interface"], label


def test_artifact_control_interface_rejects_missing_or_invalid_fields() -> None:

    artifact = build_sample_policy_artifact()
    payload = artifact._json_payload()
    payload.pop("control_interface")
    with pytest.raises(ConfigError) as missing:
        PolicyArtifact.from_bytes(_rewrite_json_payload(artifact, payload))
    assert missing.value.code == "ARTIFACT_MISSING_FIELD"

    with pytest.raises(ConfigError) as bad_frame:
        ControlInterface(kind="custom", coordinate_frame="ros_right_handed", channels=())
    assert bad_frame.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"

    with pytest.raises(ConfigError) as bad_unit:
        ControlChannelSpec(
            name="velocity",
            width=1,
            default_values=(0.0,),
            recommended_min=(-1.0,),
            recommended_max=(1.0,),
            units=("km/h",),
        )
    assert bad_unit.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"

    for bad_bounds in (
        ((0.0,), (0.5,), (1.0,)),
        ((1.5,), (0.0,), (1.0,)),
        ((float("nan"),), (-1.0,), (1.0,)),
        ((0.0,), (-1.0,), (float("inf"),)),
        ((0.0, 0.0), (-1.0,), (1.0,)),
    ):
        defaults, rmin, rmax = bad_bounds
        with pytest.raises(ConfigError) as bound_err:
            ControlChannelSpec(
                name="velocity",
                width=1,
                default_values=defaults,
                recommended_min=rmin,
                recommended_max=rmax,
                units=("m/s",),
            )
        assert bound_err.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"

    ch = ControlChannelSpec(
        name="velocity",
        width=1,
        default_values=(0.0,),
        recommended_min=(-1.0,),
        recommended_max=(1.0,),
        units=("m/s",),
    )
    with pytest.raises(ConfigError) as dup_err:
        ControlInterface(kind="custom", channels=(ch, ch))
    assert dup_err.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"

    vel_3 = ControlChannelSpec(
        name="velocity",
        width=3,
        default_values=(0.0, 0.0, 0.0),
        recommended_min=(-0.5, -0.3, -1.0),
        recommended_max=(0.5, 0.3, 1.0),
        units=("m/s", "m/s", "rad/s"),
    )
    with pytest.raises(ConfigError) as missing_loco:
        ControlInterface(kind="planar_locomotion", channels=(vel_3,), locomotion=None)
    assert missing_loco.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"

    with pytest.raises(ConfigError) as dup_idx:
        LocomotionMapping(channel="velocity", forward_index=0, yaw_rate_index=0, lateral_index=None)
    assert dup_idx.value.code in {"ARTIFACT_CONTROL_INTERFACE_INVALID", "ARTIFACT_TYPE_MISMATCH"}

    with pytest.raises(ConfigError) as neg_idx:
        LocomotionMapping(channel="velocity", forward_index=-1, yaw_rate_index=1, lateral_index=None)
    assert neg_idx.value.code in {"ARTIFACT_CONTROL_INTERFACE_INVALID", "ARTIFACT_TYPE_MISMATCH"}

    with pytest.raises(ConfigError) as oob_idx:
        ControlInterface(
            kind="planar_locomotion",
            channels=(vel_3,),
            locomotion=LocomotionMapping(channel="velocity", forward_index=0, yaw_rate_index=3, lateral_index=1),
        )
    assert oob_idx.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"

    bad_unit_vel = ControlChannelSpec(
        name="velocity",
        width=2,
        default_values=(0.0, 0.0),
        recommended_min=(-1.0, -1.0),
        recommended_max=(1.0, 1.0),
        units=("scalar", "rad/s"),
    )
    with pytest.raises(ConfigError) as loco_unit_err:
        ControlInterface(
            kind="planar_locomotion",
            channels=(bad_unit_vel,),
            locomotion=LocomotionMapping(channel="velocity", forward_index=0, yaw_rate_index=1),
        )
    assert loco_unit_err.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"

    with pytest.raises(ConfigError) as custom_loco:
        ControlInterface(
            kind="custom",
            channels=(vel_3,),
            locomotion=LocomotionMapping(channel="velocity", forward_index=0, yaw_rate_index=2, lateral_index=1),
        )
    assert custom_loco.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"

    missing_cmd_channel = build_sample_policy_artifact(
        obs_width=4,
        act_width=2,
        control_interface=ControlInterface(kind="custom", channels=()),
        observation_plan=_observation_plan_with_command("velocity", 3, total_width=4),
    )
    with pytest.raises(ConfigError) as cmd_missing:
        missing_cmd_channel.validate()
    assert cmd_missing.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"

    width_mismatch_channel = build_sample_policy_artifact(
        obs_width=4,
        act_width=2,
        control_interface=ControlInterface(
            kind="planar_locomotion",
            channels=(vel_3,),
            locomotion=LocomotionMapping(channel="velocity", forward_index=0, yaw_rate_index=2, lateral_index=1),
        ),
        observation_plan=_observation_plan_with_command("velocity", 2, total_width=4),
    )
    with pytest.raises(ConfigError) as cmd_width:
        width_mismatch_channel.validate()
    assert cmd_width.value.code == "ARTIFACT_CONTROL_INTERFACE_INVALID"


def test_parity_corpus_artifact_round_trips() -> None:

    assert _CORPUS_PATH.is_file(), f"missing artifact corpus {_CORPUS_PATH}"
    artifact = PolicyArtifact.read(_CORPUS_PATH)
    assert artifact.task_id == "cartpole.balance"
    assert artifact.robot_id == "cartpole"
    assert [op.op for op in artifact.observation_plan.ops] == ["select"]
    assert artifact.observation_plan.group_widths["policy"] == 4
    assert artifact.action_plan.policy_width == 2
    model = onnx.load_model_from_string(artifact.onnx)
    onnx.checker.check_model(model)
    assert model.graph.input[0].type.tensor_type.shape.dim[-1].dim_value == 4
    assert model.graph.output[0].type.tensor_type.shape.dim[-1].dim_value == 2
    artifact.validate()


def test_artifact_validate_rejects_non_policy_observation_groups() -> None:

    leaked_plan = ObservationPlan(
        state_requirements=("robot.joint.left_c1.joint_position", "robot.root.linear_velocity"),
        ops=(
            PlanOp(
                op="select",
                inputs=(),
                output="joint",
                width=4,
                params={"field": "robot.joint.left_c1.joint_position"},
            ),
            PlanOp(
                op="select",
                inputs=(),
                output="priv",
                width=3,
                params={"field": "robot.root.linear_velocity"},
            ),
        ),
        groups={"policy": ("joint",), "critic": ("joint", "priv")},
        group_widths={"policy": 4, "critic": 7},
        plan_version=PLAN_VERSION,
    )
    artifact = build_sample_policy_artifact(obs_width=4, act_width=2, observation_plan=leaked_plan)
    with pytest.raises(ConfigError) as exc_info:
        artifact.validate()
    assert exc_info.value.code == "ARTIFACT_OBS_WIDTH_MISMATCH"
    assert "critic" in str(exc_info.value)


@pytest.mark.parametrize(
    ("key", "bad"),
    [
        ("axis", "z"),
        ("coordinate", "invalid"),
        ("unit", "m"),
        ("target_mode", "velocity"),
        ("index", True),
        ("stiffness", 0),
    ],
)
def test_actuator_binding_rejects_corrupt_column(key: str, bad: object) -> None:
    runtime = build_sample_policy_artifact().robot_runtime.to_json()
    runtime["actuators"][0][key] = bad
    with pytest.raises(ConfigError) as error:
        RobotRuntime.from_json(runtime)
    assert error.value.path == f"robot_runtime.actuators[0].{key}"


def test_actuator_binding_rejects_column_swap_and_duplicate_joint() -> None:
    runtime = build_sample_policy_artifact().robot_runtime.to_json()
    rows = runtime["actuators"]
    rows.reverse()
    with pytest.raises(ConfigError, match="index"):
        RobotRuntime.from_json(runtime)
    rows.reverse()
    rows[1]["joint"] = rows[0]["joint"].upper()
    with pytest.raises(ConfigError, match="joint"):
        RobotRuntime.from_json(runtime)


@pytest.mark.parametrize("swap", ["joint", "command_fields", "slice"])
def test_flatwalk_rejects_misrouted_actions(swap: str) -> None:
    sample = "engine/Plugins/UERLEngine/Content/Samples/PhantomX/DA_PhantomX_FlatWalk.uerlpol"
    artifact = PolicyArtifact.read(Path(__file__).resolve().parents[3] / sample)
    artifact.validate()
    payload = artifact._json_payload()
    plan = payload["action_plan"]
    if swap == "joint":
        a, b = payload["robot_runtime"]["actuators"][:2]
        a["joint"], b["joint"] = b["joint"], a["joint"]
    elif swap == "command_fields":
        fields = plan["command_fields"]
        fields[0], fields[1] = fields[1], fields[0]
    else:
        a, b = [op["params"] for op in plan["ops"] if op["op"] == "slice"][:2]
        a["start"], b["start"] = b["start"], a["start"]
    with pytest.raises(ConfigError, match=swap):
        PolicyArtifact.from_bytes(_rewrite_json_payload(artifact, payload))


def test_grouped_command_binding_preserves_non_identity_sources() -> None:
    artifact = PolicyArtifact.read(_CORPUS_PATH)
    payload = artifact._json_payload()
    plan = payload["action_plan"]
    raw = plan["ops"][0]
    plan["ops"] = [raw]
    for start, name in enumerate(("a", "b")):
        plan["ops"].append(
            {
                "op": "slice",
                "inputs": [raw["output"]],
                "output": name,
                "params": {"start": start, "width": 1},
                "width": 1,
            }
        )
    plan["ops"].append({"op": "concat", "inputs": ["b", "a"], "output": "cmd", "params": {}, "width": 2})
    for column, source in zip(payload["action_columns"], (1, 0), strict=True):
        column["source"] = source
    restored = PolicyArtifact.from_bytes(_rewrite_json_payload(artifact, payload))
    restored.validate()
    assert restored._json_payload()["action_columns"] == payload["action_columns"]
