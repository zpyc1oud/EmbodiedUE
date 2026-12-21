from __future__ import annotations

import json
from dataclasses import replace
from pathlib import Path

import numpy as np
import onnx
import pytest
import torch
from onnx import TensorProto, helper, numpy_helper

from kinegen.core.inputs import InputField, InputSpec, ResolvedInput
from kinegen.core.mdp.plan import ActionPlan, ObservationPlan, PlanOp
from kinegen.errors import ConfigError
from kinegen.policy.artifact import (
    POLICY_METADATA_KEY,
    ArtifactMetadata,
    ArtifactTiming,
    ControlChannelSpec,
    ControlInterface,
    PolicyArtifact,
    RobotRuntime,
    RobotRuntimeActuator,
)
from kinegen.policy.e2e_graph import (
    E2E_ACTUATOR_TARGETS_OUTPUT,
    E2E_INPUT_NAME,
    E2E_POLICY_ACTION_OUTPUT,
    build_e2e_artifact,
)
from kinegen.policy.reference import ReferencePolicyRunner

_REPO = Path(__file__).resolve().parents[2]
_BASELINE_DIR = _REPO / "tests/parity/fixtures/deploy_baseline"


@pytest.mark.parametrize(
    "case_file",
    [
        "da_phantomx_flatwalk.json",
        "phantomx_continuous_smooth.json",
        "cartpole_controller.json",
    ],
)
def test_e2e_onnx_matches_frozen_baseline_golden(case_file: str) -> None:
    payload = json.loads((_BASELINE_DIR / case_file).read_text(encoding="utf-8"))
    artifact = PolicyArtifact.read(_REPO / str(payload["artifact"]))
    assert artifact.frame_layout
    assert artifact.output_layout

    runner = ReferencePolicyRunner(artifact)
    runner.reset()

    max_act_diff = 0.0
    max_tgt_diff = 0.0
    for step in payload["steps"]:
        raw = {k: torch.tensor([v], dtype=torch.float32) for k, v in step["raw_state"].items()}
        cmds = {k: torch.tensor([v], dtype=torch.float32) for k, v in step["commands"].items()}
        dt = float(step["control_frame_dt"]) if "control_frame_dt" in step else None
        elapsed = float(step["episode_elapsed_s"]) if "episode_elapsed_s" in step else None
        reset_history = bool(step["history_reset"])
        prev = torch.tensor([step["previous_action"]], dtype=torch.float32) if "previous_action" in step else None

        out = runner.step(
            raw,
            cmds,
            control_frame_dt=dt,
            episode_elapsed_s=elapsed,
            reset_history=reset_history,
            previous_action=prev,
        )
        act_arr = out["action"].reshape(-1).numpy()
        tgt_arr = out["actuator_targets"].reshape(-1).numpy()
        exp_act = np.asarray(step["expected_action"], dtype=np.float32)
        exp_tgt = np.asarray(step["expected_targets"], dtype=np.float32)
        max_act_diff = max(max_act_diff, float(np.max(np.abs(act_arr - exp_act))))
        max_tgt_diff = max(max_tgt_diff, float(np.max(np.abs(tgt_arr - exp_tgt))))

    assert max_act_diff <= 1e-5, f"{case_file}: policy_action drift {max_act_diff}"
    assert max_tgt_diff <= 1e-5, f"{case_file}: actuator_targets drift {max_tgt_diff}"


def test_e2e_resolves_outputs_by_name_even_when_reversed() -> None:
    payload = json.loads((_BASELINE_DIR / "cartpole_controller.json").read_text(encoding="utf-8"))
    artifact = PolicyArtifact.read(_REPO / str(payload["artifact"]))

    model = onnx.load_from_string(artifact.onnx)
    assert [o.name for o in model.graph.output] == [E2E_POLICY_ACTION_OUTPUT, E2E_ACTUATOR_TARGETS_OUTPUT]
    first, second = model.graph.output[0], model.graph.output[1]
    del model.graph.output[:]
    model.graph.output.extend([second, first])
    reversed_bytes = bytes(model.SerializeToString())

    reversed_artifact = PolicyArtifact.from_bytes(reversed_bytes)
    runner_a = ReferencePolicyRunner(artifact)
    runner_b = ReferencePolicyRunner(reversed_artifact)

    step = payload["steps"][0]
    raw = {k: torch.tensor([v], dtype=torch.float32) for k, v in step["raw_state"].items()}
    cmds = {k: torch.tensor([v], dtype=torch.float32) for k, v in step["commands"].items()}
    out_a = runner_a.step(raw, cmds)
    out_b = runner_b.step(raw, cmds)
    np.testing.assert_allclose(out_a["action"].numpy(), out_b["action"].numpy(), atol=0.0, rtol=0.0)
    np.testing.assert_allclose(out_a["actuator_targets"].numpy(), out_b["actuator_targets"].numpy(), atol=0.0, rtol=0.0)


def test_e2e_rejects_swapped_frame_layout_and_output_layout() -> None:
    artifact = PolicyArtifact.read(_REPO / "engine/Content/UERLHost/Policies/PhantomXContinuousSmooth.onnx")

    swapped_slots = list(artifact.frame_layout)
    s0, s1 = swapped_slots[0], swapped_slots[1]
    swapped_slots[0] = replace(s1, offset=0)
    swapped_slots[1] = replace(s0, offset=s1.width)
    bad_frame = replace(artifact, frame_layout=tuple(swapped_slots))
    with pytest.raises(ConfigError, match="state_requirements"):
        bad_frame.validate()

    swapped_out = list(artifact.output_layout)
    swapped_out[0], swapped_out[1] = (
        replace(swapped_out[1], index=0),
        replace(swapped_out[0], index=1),
    )
    bad_out = replace(artifact, output_layout=tuple(swapped_out))
    with pytest.raises(ConfigError, match="output_layout"):
        bad_out.validate()


def test_e2e_rejects_unknown_format_version_key() -> None:
    artifact = PolicyArtifact.read(_REPO / "tests/parity/cases/controller/cartpole_controller.onnx")
    model = onnx.load_from_string(artifact.onnx)
    for entry in model.metadata_props:
        if entry.key == POLICY_METADATA_KEY:
            meta = json.loads(entry.value)
            meta["format_version"] = 2
            entry.value = json.dumps(meta)
    with pytest.raises(ConfigError, match="unknown"):
        PolicyArtifact.from_bytes(bytes(model.SerializeToString()))


def _make_linear_actor_onnx(in_dim: int, out_dim: int, seed: int = 7) -> bytes:
    rng = np.random.default_rng(seed)
    w = rng.normal(0.0, 0.2, size=(in_dim, out_dim)).astype(np.float32)
    b = rng.normal(0.0, 0.1, size=(out_dim,)).astype(np.float32)
    graph = helper.make_graph(
        nodes=[
            helper.make_node("MatMul", inputs=["obs", "W"], outputs=["mm"]),
            helper.make_node("Add", inputs=["mm", "B"], outputs=["act"]),
        ],
        name="linear_actor",
        inputs=[helper.make_tensor_value_info("obs", TensorProto.FLOAT, [1, in_dim])],
        outputs=[helper.make_tensor_value_info("act", TensorProto.FLOAT, [1, out_dim])],
        initializer=[numpy_helper.from_array(w, "W"), numpy_helper.from_array(b, "B")],
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 17)], ir_version=9)
    onnx.checker.check_model(model)
    return bytes(model.SerializeToString())


def test_e2e_effort_mode_and_rough_heightmap_input_contract_roundtrip() -> None:
    obs_plan = ObservationPlan(
        state_requirements=("robot.joint_position", "robot.terrain_height"),
        ops=(
            PlanOp(op="select", inputs=(), output="jpos", width=1, params={"field": "robot.joint_position"}),
            PlanOp(op="select", inputs=(), output="hmap", width=8, params={"field": "robot.terrain_height"}),
            PlanOp(op="command", inputs=(), output="cmd", width=1, params={"channel": "effort_ref", "width": 1}),
            PlanOp(op="phase_clock", inputs=(), output="phase", width=2, params={"frequency_hz": 1.75}),
            PlanOp(op="previous_action", inputs=(), output="prev", width=1, params={"width": 1}),
        ),
        groups={"policy": ("jpos", "hmap", "cmd", "phase", "prev")},
        group_widths={"policy": 13},
    )
    act_plan = ActionPlan(
        ops=(
            PlanOp(op="policy_action", inputs=(), output="raw", width=1, params={"width": 1}),
            PlanOp(op="clip", inputs=("raw",), output="clipped", width=1, params={"low": -1.0, "high": 1.0}),
            PlanOp(op="scale", inputs=("clipped",), output="effort_cmd", width=1, params={"factor": 12.5}),
        ),
        command_fields=("effort_cmd",),
        policy_width=1,
    )
    runtime = RobotRuntime(
        actuators=(
            RobotRuntimeActuator(
                index=0,
                joint="cart_joint",
                target_mode="effort",
                coordinate="linear_x",
                axis="x",
                unit="N",
                stiffness=0.0,
                damping=0.5,
                effort_limit=20.0,
                default_position=0.0,
            ),
        )
    )
    control = ControlInterface(
        kind="custom",
        channels=(
            ControlChannelSpec(
                name="effort_ref",
                width=1,
                default_values=(0.0,),
                recommended_min=(-1.0,),
                recommended_max=(1.0,),
                units=("scalar",),
            ),
        ),
    )
    heightmap_req = ResolvedInput(
        spec=InputSpec(
            name="terrain_scan",
            provider_id="uerl.ray_ground",
            provider_version=1,
            parameters={"grid_x": 4, "grid_y": 2, "resolution_m": 0.1},
        ),
        fields=(
            InputField(
                name="robot.terrain_height",
                shape=(8,),
                unit="m",
                frame="robot_root",
                semantic="heightmap",
                source="uerl.ray_ground",
            ),
        ),
    )
    artifact = build_e2e_artifact(
        task_id="test.rough_effort",
        robot_id="test.cart",
        observation_plan=obs_plan,
        action_plan=act_plan,
        robot_runtime=runtime,
        control_interface=control,
        timing=ArtifactTiming(physics_dt=0.005, decimation_min=1, decimation_max=4),
        actor_onnx=_make_linear_actor_onnx(13, 1, seed=42),
        metadata=ArtifactMetadata(
            run_hash="deadbeef", git_identity={"commit": "test", "ref": "refs/heads/test", "dirty": False}
        ),
        input_requirements=(heightmap_req,),
    )
    assert artifact.input_requirements == (heightmap_req,)
    assert artifact.output_layout[0].target_mode == "effort"
    assert artifact.output_layout[0].unit == "N"
    assert any(slot.source == "robot.terrain_height" and slot.width == 8 for slot in artifact.frame_layout)

    model = onnx.load_from_string(artifact.onnx)
    assert [i.name for i in model.graph.input] == [E2E_INPUT_NAME]
    assert {o.name for o in model.graph.output} == {E2E_POLICY_ACTION_OUTPUT, E2E_ACTUATOR_TARGETS_OUTPUT}

    runner = ReferencePolicyRunner(artifact)
    out = runner.step(
        {
            "robot.joint_position": torch.tensor([[0.25]], dtype=torch.float32),
            "robot.terrain_height": torch.tensor(
                [[0.0, 0.05, -0.02, 0.1, 0.0, -0.03, 0.04, 0.01]], dtype=torch.float32
            ),
        },
        {"effort_ref": torch.tensor([[0.5]], dtype=torch.float32)},
        episode_elapsed_s=10000.001,
    )
    expected_target = np.clip(out["action"].numpy(), -1.0, 1.0) * 12.5
    np.testing.assert_allclose(out["actuator_targets"].numpy(), expected_target, atol=1e-6)


@pytest.mark.parametrize(
    ("mutate_kind",),
    [
        ("output_int32",),
        ("output_batch2",),
        ("input_int32",),
        ("input_batch2",),
    ],
)
def test_e2e_rejects_invalid_onnx_abi(mutate_kind: str) -> None:
    artifact = PolicyArtifact.read(_REPO / "tests/parity/cases/artifact/tiny_mlp.onnx")
    model = onnx.load_from_string(artifact.onnx)
    if mutate_kind == "output_int32":
        model.graph.output[0].type.tensor_type.elem_type = TensorProto.INT32
    elif mutate_kind == "output_batch2":
        model.graph.output[0].type.tensor_type.shape.dim[0].dim_value = 2
    elif mutate_kind == "input_int32":
        model.graph.input[0].type.tensor_type.elem_type = TensorProto.INT32
    elif mutate_kind == "input_batch2":
        model.graph.input[0].type.tensor_type.shape.dim[0].dim_value = 2
    with pytest.raises(ConfigError) as exc_info:
        PolicyArtifact.from_bytes(model.SerializeToString())
    assert exc_info.value.code == "ARTIFACT_ONNX_INVALID"


def test_e2e_rejects_frame_layout_phase_frequency_drift() -> None:
    artifact = PolicyArtifact.read(
        _REPO / "engine/Plugins/UERLEngine/Content/Samples/PhantomX/DA_PhantomX_FlatWalk.onnx"
    )
    model = onnx.load_from_string(artifact.onnx)
    for prop in model.metadata_props:
        if prop.key == "kinegen.policy":
            meta = json.loads(prop.value)
            mutated = False
            for slot in meta["frame_layout"]:
                if slot["kind"] == "phase_clock":
                    slot["frequency_hz"] = float(slot["frequency_hz"]) + 1.0
                    mutated = True
            assert mutated
            prop.value = json.dumps(meta)
    with pytest.raises(ConfigError) as exc_info:
        PolicyArtifact.from_bytes(model.SerializeToString())
    assert exc_info.value.code == "ARTIFACT_OBS_WIDTH_MISMATCH"


def test_e2e_rejects_smooth_swapped_command_and_previous_action_slots() -> None:
    artifact = PolicyArtifact.read(_REPO / "engine/Content/UERLHost/Policies/PhantomXContinuousSmooth.onnx")
    model = onnx.load_from_string(artifact.onnx)
    for prop in model.metadata_props:
        if prop.key == "kinegen.policy":
            meta = json.loads(prop.value)
            layout = meta["frame_layout"]
            cmd_idx = next(i for i, slot in enumerate(layout) if slot["kind"] == "command")
            prev_idx = next(i for i, slot in enumerate(layout) if slot["kind"] == "previous_action")
            layout[cmd_idx], layout[prev_idx] = layout[prev_idx], layout[cmd_idx]
            offset = 0
            for slot in layout:
                slot["offset"] = offset
                offset += int(slot["width"])
            prop.value = json.dumps(meta)
    with pytest.raises(ConfigError) as exc_info:
        PolicyArtifact.from_bytes(model.SerializeToString())
    assert exc_info.value.code == "ARTIFACT_OBS_WIDTH_MISMATCH"
