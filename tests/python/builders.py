"""Shared Test Data Builders for offline Python unit and integration tests."""

from __future__ import annotations

import math
from collections.abc import Mapping, Sequence
from pathlib import Path

import numpy as np
import torch

from uerl.core.config import ObsType, RobotSpec, RobotTopology, merge_robot_spec, parse_robot_config
from uerl.core.direct.robot_observation import ObservationShapeTable, robot_observation_schema
from uerl.core.direct.types import PhysicalCommandBatch, StepContext
from uerl.core.mdp.plan import PLAN_VERSION, ActionPlan, ObservationPlan, PlanOp
from uerl.policy.artifact import (
    ARTIFACT_FORMAT_VERSION,
    ArtifactMetadata,
    ArtifactTiming,
    ControlInterface,
    PolicyArtifact,
    RobotRuntime,
    RobotRuntimeActuator,
)
from uerl.tasks.phantomx.config import (
    PHANTOMX_COMMAND_FIELDS,
    PHANTOMX_JOINTS,
    load_phantomx_training_config,
)

_IDENTITY_FRAME: dict[str, list[float]] = {
    "position_metres": [0.0, 0.0, 0.0],
    "rotation_xyzw": [0.0, 0.0, 0.0, 1.0],
}

CARTPOLE_SHAPES = ObservationShapeTable(
    {
        ObsType.JOINT_POSITION: (),
        ObsType.JOINT_VELOCITY: (),
    }
)


_CARTPOLE_SPEC_YAML = """
actuators:
  - joint: cart
    stiffness: 0.0
    damping: 1.0
    effort_limit: 100.0
    default_pos: 0.0
    action_scale: 100.0
observations:
  - type: joint_position
    joint: pole
  - type: joint_velocity
    joint: pole
  - type: joint_position
    joint: cart
  - type: joint_velocity
    joint: cart
reset:
  distributions: []
"""


def build_revolute_joint_payload(
    name: str,
    parent_body_index: int,
    child_body_index: int,
    *,
    lower_limit: float = -1.0,
    upper_limit: float = 1.0,
    parent_x: float = 0.0,
) -> dict[str, object]:
    """Build a canonical 1-DOF revolute joint descriptor payload."""
    parent_frame = (
        _IDENTITY_FRAME
        if parent_x == 0.0
        else {
            "position_metres": [parent_x, 0.0, 0.0],
            "rotation_xyzw": [0.0, 0.0, 0.0, 1.0],
        }
    )
    return {
        "name": name,
        "parent_body_index": parent_body_index,
        "child_body_index": child_body_index,
        "degrees_of_freedom": 1,
        "coordinate": "twist",
        "coordinate_type": "revolute",
        "unit": "rad",
        "default_position": 0.0,
        "lower_limit": lower_limit,
        "upper_limit": upper_limit,
        "child_frame": _IDENTITY_FRAME,
        "parent_frame": parent_frame,
    }


def build_chain_topology(
    body_names: Sequence[str],
    joint_names: Sequence[str],
    *,
    asset_path: str = "/Game/Test/SK_Test",
    fixed_base: bool = False,
    lower_limit: float = -1.0,
    upper_limit: float = 1.0,
) -> RobotTopology:
    """Build a serial-chain RobotTopology connecting consecutive bodies."""
    if len(body_names) != len(joint_names) + 1:
        raise ValueError("body_names must contain exactly len(joint_names) + 1 entries")
    joints = [
        build_revolute_joint_payload(
            name,
            parent_body_index=index,
            child_body_index=index + 1,
            lower_limit=lower_limit,
            upper_limit=upper_limit,
        )
        for index, name in enumerate(joint_names)
    ]
    return RobotTopology.from_response(
        {
            "asset_path": asset_path,
            "body_names": list(body_names),
            "body_motion_types": ["simulated"] * len(body_names),
            "root_body_index": 0,
            "fixed_base": fixed_base,
            "joints": joints,
        }
    )


def build_phantomx_robot_spec(
    training_path: Path | None = None,
    *,
    joint_limit: float = math.pi,
    offset_legs: bool = True,
    parent_x: float | None = None,
) -> RobotSpec:
    """Build a merged PhantomX RobotSpec using the canonical 6-leg topology."""
    training = (
        load_phantomx_training_config(training_path) if training_path is not None else load_phantomx_training_config()
    )
    body_names = ["base_link", *PHANTOMX_JOINTS]
    joints = [
        build_revolute_joint_payload(
            joint,
            parent_body_index=0 if index % 3 == 0 else index,
            child_body_index=index + 1,
            lower_limit=-joint_limit,
            upper_limit=joint_limit,
            parent_x=(parent_x if parent_x is not None else (float(index - index % 3) if offset_legs else 0.0)),
        )
        for index, joint in enumerate(PHANTOMX_JOINTS)
    ]
    topology = RobotTopology.from_response(
        {
            "asset_path": training.robot_asset_path,
            "body_names": body_names,
            "body_motion_types": ["simulated"] * len(body_names),
            "root_body_index": 0,
            "fixed_base": False,
            "joints": joints,
        }
    )
    return merge_robot_spec(training.robot_config, topology)


def build_cartpole_robot_spec() -> RobotSpec:
    """Build a merged canonical CartPole RobotSpec for offline unit tests."""
    config = parse_robot_config(_CARTPOLE_SPEC_YAML)
    pole_frame = {"position_metres": [0.0, 0.0, 0.1], "rotation_xyzw": [0.0, 0.0, 0.0, 1.0]}
    topology = RobotTopology.from_response(
        {
            "asset_path": "/Game/Robots/CartPole/SKM_CartPole",
            "body_names": ["base", "cart", "pole"],
            "body_motion_types": ["kinematic", "simulated", "simulated"],
            "root_body_index": 0,
            "fixed_base": True,
            "joints": [
                {
                    "name": "cart",
                    "parent_body_index": 0,
                    "child_body_index": 1,
                    "degrees_of_freedom": 1,
                    "coordinate": "linear_x",
                    "coordinate_type": "prismatic",
                    "unit": "m",
                    "default_position": 0.0,
                    "lower_limit": -1.0,
                    "upper_limit": 1.0,
                    "child_frame": _IDENTITY_FRAME,
                    "parent_frame": _IDENTITY_FRAME,
                },
                {
                    "name": "pole",
                    "parent_body_index": 1,
                    "child_body_index": 2,
                    "degrees_of_freedom": 1,
                    "coordinate": "twist",
                    "coordinate_type": "revolute",
                    "unit": "rad",
                    "default_position": 0.0,
                    "lower_limit": -3.14,
                    "upper_limit": 3.14,
                    "child_frame": pole_frame,
                    "parent_frame": pole_frame,
                },
            ],
        }
    )
    return merge_robot_spec(config, topology)


def build_step_context(
    *,
    rows: int | None = None,
    action_dim: int = 1,
    raw_state: Mapping[str, torch.Tensor] | None = None,
    episode_steps: torch.Tensor | None = None,
    episode_elapsed_s: torch.Tensor | None = None,
    transition_state: Mapping[str, torch.Tensor] | None = None,
    policy_actions: torch.Tensor | None = None,
    previous_policy_actions: torch.Tensor | None = None,
    physical_command: PhysicalCommandBatch | None = None,
    fault_dtype: torch.dtype = torch.uint16,
    transition_dt: float | None = None,
) -> StepContext:
    """Build a valid default StepContext with optional field overrides."""
    if rows is None:
        rows = int(episode_steps.shape[0]) if episode_steps is not None else 2
    steps = episode_steps if episode_steps is not None else torch.zeros(rows, dtype=torch.long)
    return StepContext(
        raw_state=dict(raw_state) if raw_state is not None else {},
        previous_policy_actions=(
            previous_policy_actions if previous_policy_actions is not None else torch.zeros(rows, action_dim)
        ),
        policy_actions=policy_actions if policy_actions is not None else torch.zeros(rows, action_dim),
        physical_command=physical_command if physical_command is not None else PhysicalCommandBatch({}),
        transition_state=dict(transition_state) if transition_state is not None else {},
        state_valid=torch.ones(rows, dtype=torch.bool),
        slot_fault_code=torch.zeros(rows, dtype=fault_dtype),
        episode_steps=steps,
        episode_elapsed_s=episode_elapsed_s,
        transition_dt=transition_dt,
    )


def build_tiny_mlp_onnx(input_width: int, output_width: int) -> bytes:
    """Build a minimal real 2-layer MLP ONNX model (MatMul+Add twice)."""
    import onnx
    from onnx import TensorProto, helper

    hidden = max(input_width, output_width)
    w1 = np.eye(input_width, hidden, dtype=np.float32)
    b1 = np.zeros((hidden,), dtype=np.float32)
    w2 = np.eye(hidden, output_width, dtype=np.float32)
    b2 = np.zeros((output_width,), dtype=np.float32)
    graph = helper.make_graph(
        [
            helper.make_node("MatMul", ["X", "W1"], ["H"]),
            helper.make_node("Add", ["H", "B1"], ["H1"]),
            helper.make_node("MatMul", ["H1", "W2"], ["Z"]),
            helper.make_node("Add", ["Z", "B2"], ["Y"]),
        ],
        "tiny_mlp",
        [helper.make_tensor_value_info("X", TensorProto.FLOAT, ["N", input_width])],
        [helper.make_tensor_value_info("Y", TensorProto.FLOAT, ["N", output_width])],
        [
            helper.make_tensor("W1", TensorProto.FLOAT, list(w1.shape), w1.flatten().tolist()),
            helper.make_tensor("B1", TensorProto.FLOAT, list(b1.shape), b1.tolist()),
            helper.make_tensor("W2", TensorProto.FLOAT, list(w2.shape), w2.flatten().tolist()),
            helper.make_tensor("B2", TensorProto.FLOAT, list(b2.shape), b2.tolist()),
        ],
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    onnx.checker.check_model(model)
    return bytes(model.SerializeToString())


def build_sample_observation_plan(policy_width: int, *, sentinel_output: str = "joint") -> ObservationPlan:
    """Build a minimal 1-op ObservationPlan for policy artifact/export tests."""
    return ObservationPlan(
        state_requirements=("robot.joint.left_c1.joint_position",),
        ops=(
            PlanOp(
                op="select",
                inputs=(),
                output=sentinel_output,
                width=policy_width,
                params={"field": "robot.joint.left_c1.joint_position"},
            ),
        ),
        groups={"policy": (sentinel_output,)},
        group_widths={"policy": policy_width},
        plan_version=PLAN_VERSION,
    )


def build_sample_action_plan(policy_width: int) -> ActionPlan:
    """Build a minimal policy_action -> clip ActionPlan for artifact/export tests."""
    return ActionPlan(
        ops=(
            PlanOp(op="policy_action", inputs=(), output="raw", width=policy_width),
            PlanOp(
                op="clip",
                inputs=("raw",),
                output="cmd",
                width=policy_width,
                params={"low": -1.0, "high": 1.0},
            ),
        ),
        command_fields=("cmd",),
        policy_width=policy_width,
        plan_version=PLAN_VERSION,
    )


def build_sample_robot_runtime(*, actuator_count: int = 2) -> RobotRuntime:
    """Build a minimal RobotRuntime with uniform synthetic actuators."""
    return RobotRuntime(
        actuators=tuple(
            RobotRuntimeActuator(
                joint=f"joint_{index}",
                stiffness=25.0,
                damping=0.5,
                effort_limit=10.0,
                default_position=0.0,
            )
            for index in range(actuator_count)
        )
    )


def build_sample_policy_metadata() -> ArtifactMetadata:
    """Build deterministic ArtifactMetadata for offline policy tests."""
    return ArtifactMetadata(
        run_hash="a" * 64,
        git_identity={"commit": "deadbeef", "ref": "main", "dirty": False},
    )


def build_sample_policy_artifact(
    *,
    obs_width: int = 4,
    act_width: int = 2,
    onnx_bytes: bytes | None = None,
    control_interface: ControlInterface | None = None,
    observation_plan: ObservationPlan | None = None,
) -> PolicyArtifact:
    return PolicyArtifact(
        format_version=ARTIFACT_FORMAT_VERSION,
        task_id="cartpole.balance",
        robot_id="cartpole",
        observation_plan=observation_plan if observation_plan is not None else build_sample_observation_plan(obs_width),
        action_plan=build_sample_action_plan(act_width),
        robot_runtime=build_sample_robot_runtime(actuator_count=act_width),
        control_interface=(
            control_interface if control_interface is not None else ControlInterface(kind="custom", channels=())
        ),
        onnx=onnx_bytes if onnx_bytes is not None else build_tiny_mlp_onnx(obs_width, act_width),
        metadata=build_sample_policy_metadata(),
        timing=ArtifactTiming(1.0 / 60.0, 1, 1),
    )


def build_tiny_robot_spec(*, include_contact_force: bool = False) -> RobotSpec:
    """Build a minimal 1-joint (base -> hip -> link) RobotSpec for manager unit tests."""
    contact_block = "  - type: contact_force\n    body: base\n" if include_contact_force else ""
    config = parse_robot_config(
        f"""
actuators:
  - joint: hip
    stiffness: 1.0
    damping: 0.1
    effort_limit: 1.0
    default_pos: 0.0
    action_scale: 1.0
observations:
  - type: joint_position
    joint: hip
  - type: body_pose
    body: base
{contact_block}reset:
  distributions:
    - type: joint_position
      joint: hip
      distribution:
        type: constant
        lower: 0.0
        upper: 0.0
        stream_id: reset.hip
"""
    )
    return merge_robot_spec(config, build_chain_topology(("base", "link"), ("hip",)))


def build_phantomx_state(
    spec: RobotSpec,
    shapes: ObservationShapeTable,
    *,
    num_envs: int = 1,
    joint_position: torch.Tensor | None = None,
    joint_velocity: torch.Tensor | None = None,
    pose: torch.Tensor | None = None,
    linear_velocity: torch.Tensor | None = None,
    angular_velocity: torch.Tensor | None = None,
    ground_clearance: torch.Tensor | None = None,
    terrain_height: torch.Tensor | None = None,
    contact: torch.Tensor | None = None,
    contact_force: torch.Tensor | None = None,
    initial_command: torch.Tensor | None = None,
    heading_command: torch.Tensor | None = None,
    post_turn_command: torch.Tensor | None = None,
    keep_scalar_dims: bool = False,
) -> dict[str, torch.Tensor]:
    """Build a valid PhantomX raw_state dict matching ``robot_observation_schema``."""
    terrain_shape = shapes.shape_for(ObsType.TERRAIN_HEIGHT)
    jp = (
        torch.tensor([a.default_pos for a in spec.actuators]).repeat(num_envs, 1)
        if joint_position is None
        else joint_position
    )
    jv = torch.zeros(num_envs, len(spec.actuators)) if joint_velocity is None else joint_velocity
    body_pose = torch.tensor([[0.0, 0.0, 0.18, 0.0, 0.0, 0.0, 1.0]]).repeat(num_envs, 1) if pose is None else pose
    lin_vel = torch.zeros(num_envs, 3) if linear_velocity is None else linear_velocity
    ang_vel = torch.zeros(num_envs, 3) if angular_velocity is None else angular_velocity
    clearance = (
        torch.full((num_envs, 1) if keep_scalar_dims else (num_envs,), 0.18)
        if ground_clearance is None
        else ground_clearance
    )
    terrain = torch.zeros(num_envs, *terrain_shape) if terrain_height is None else terrain_height
    ct = torch.zeros(num_envs, 6) if contact is None else contact
    cf = torch.zeros(num_envs, 7) if contact_force is None else contact_force

    values: dict[str, torch.Tensor] = {}
    pos_col = vel_col = ct_col = cf_col = 0
    for descriptor in robot_observation_schema(spec, shapes):
        name = str(descriptor["name"])
        semantic = descriptor["semantic"]
        if semantic == "joint_position":
            values[name] = jp[:, pos_col : pos_col + 1] if keep_scalar_dims else jp[:, pos_col]
            pos_col += 1
        elif semantic == "joint_velocity":
            values[name] = jv[:, vel_col : vel_col + 1] if keep_scalar_dims else jv[:, vel_col]
            vel_col += 1
        elif semantic == "body_pose":
            values[name] = body_pose
        elif semantic == "body_linear_velocity":
            values[name] = lin_vel
        elif semantic == "body_angular_velocity":
            values[name] = ang_vel
        elif semantic == "ground_clearance":
            values[name] = clearance
        elif semantic == "terrain_height":
            values[name] = terrain
        elif semantic == "contact":
            values[name] = ct[:, ct_col : ct_col + 1] if keep_scalar_dims else ct[:, ct_col]
            ct_col += 1
        elif semantic == "contact_force":
            values[name] = cf[:, cf_col : cf_col + 1] if keep_scalar_dims else cf[:, cf_col]
            cf_col += 1

    values[PHANTOMX_COMMAND_FIELDS[0]] = (
        torch.tensor([[0.5, 0.0]]).repeat(num_envs, 1) if initial_command is None else initial_command
    )
    values[PHANTOMX_COMMAND_FIELDS[1]] = torch.zeros(num_envs, 1) if heading_command is None else heading_command
    values[PHANTOMX_COMMAND_FIELDS[2]] = (
        values[PHANTOMX_COMMAND_FIELDS[0]].clone() if post_turn_command is None else post_turn_command
    )
    return values
