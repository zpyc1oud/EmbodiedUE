"""Unit and contract tests for pure-Python MDP building blocks (Issue #87)."""

from __future__ import annotations

import math

import pytest
import torch

from uerl.core.config.entity import RobotEntityCfg
from uerl.core.config.robot import (
    ConstraintFrame,
    JointTopology,
    ObsType,
    RobotSpec,
    RobotTopology,
    merge_robot_spec,
    parse_robot_config,
)
from uerl.core.direct.curriculum import CurriculumManager, CurriculumStep
from uerl.core.direct.robot_action import ROBOT_ACTUATOR_TARGET_FIELD
from uerl.core.direct.robot_observation import ObservationShapeTable
from uerl.core.direct.types import PhysicalCommandBatch, StepContext, TerminationResult
from uerl.core.mdp.executor import PlanExecutor, PlanInputs
from uerl.core.mdp.lib import commands as cmd_lib
from uerl.core.mdp.lib import curriculum as curr_lib
from uerl.core.mdp.lib import events as event_lib
from uerl.core.mdp.lib import rewards as rew_lib
from uerl.core.mdp.lib import terminations as term_lib
from uerl.core.mdp.managers.observation import ObservationManager
from uerl.core.mdp.managers.reward import RewardManager
from uerl.core.mdp.managers.termination import TerminationManager
from uerl.core.mdp.terms import (
    DoneTermCfg,
    GaussianNoiseCfg,
    ObservationCfg,
    ObsGroupCfg,
    ObsTermCfg,
    RewardCfg,
    RewTermCfg,
    TerminationCfg,
    UniformNoiseCfg,
)
from uerl.errors import ConfigError

pytestmark = pytest.mark.l1_fast


def _biped_spec() -> RobotSpec:
    config = parse_robot_config(
        """
actuators:
  - joint: hip_l
    stiffness: 20.0
    damping: 2.0
    effort_limit: 10.0
    default_pos: 0.2
    action_scale: 0.5
  - joint: hip_r
    stiffness: 20.0
    damping: 2.0
    effort_limit: 10.0
    default_pos: -0.2
    action_scale: 0.5
observations:
  - type: body_pose
    body: base
  - type: body_linear_velocity
    body: base
  - type: contact_force
    body: base
  - type: contact_force
    body: foot_l
  - type: contact_force
    body: foot_r
  - type: ground_clearance
    body: base
  - type: joint_position
    joint: hip_l
  - type: joint_position
    joint: hip_r
  - type: joint_velocity
    joint: hip_l
  - type: joint_velocity
    joint: hip_r
reset:
  distributions:
    - type: root_pose
      distribution:
        type: constant
        lower: [0.0, 0.0, 0.5, 0.0, 0.0, 0.0, 1.0]
        upper: [0.0, 0.0, 0.5, 0.0, 0.0, 0.0, 1.0]
        stream_id: reset.root_pose
    - type: root_velocity
      distribution:
        type: constant
        lower: [0.0, 0.0, 0.0, 0.0, 0.0, 0.0]
        upper: [0.0, 0.0, 0.0, 0.0, 0.0, 0.0]
        stream_id: reset.root_vel
    - type: joint_position
      joint: hip_l
      distribution:
        type: constant
        lower: 0.0
        upper: 0.0
        stream_id: reset.hip_l
    - type: joint_position
      joint: hip_r
      distribution:
        type: constant
        lower: 0.0
        upper: 0.0
        stream_id: reset.hip_r
    - type: joint_velocity
      joint: hip_l
      distribution:
        type: constant
        lower: 0.0
        upper: 0.0
        stream_id: reset.hip_l_vel
    - type: joint_velocity
      joint: hip_r
      distribution:
        type: constant
        lower: 0.0
        upper: 0.0
        stream_id: reset.hip_r_vel
"""
    )
    topology = RobotTopology(
        body_names=("base", "foot_l", "foot_r"),
        body_motion_types=("dynamic", "dynamic", "dynamic"),
        root_body_index=0,
        fixed_base=False,
        joints=(
            JointTopology(
                name="hip_l",
                parent_body_index=0,
                child_body_index=1,
                coordinate="swing1",
                coordinate_type="revolute",
                degrees_of_freedom=1,
                unit="rad",
                lower_limit=-1.0,
                upper_limit=1.0,
                default_position=0.1,
                child_frame=ConstraintFrame(position_metres=(0.0, 0.0, 0.0), rotation_xyzw=(0.0, 0.0, 0.0, 1.0)),
                parent_frame=ConstraintFrame(position_metres=(0.0, 0.0, 0.0), rotation_xyzw=(0.0, 0.0, 0.0, 1.0)),
            ),
            JointTopology(
                name="hip_r",
                parent_body_index=0,
                child_body_index=2,
                coordinate="swing1",
                coordinate_type="revolute",
                degrees_of_freedom=1,
                unit="rad",
                lower_limit=-1.0,
                upper_limit=1.0,
                default_position=-0.1,
                child_frame=ConstraintFrame(position_metres=(0.0, 0.0, 0.0), rotation_xyzw=(0.0, 0.0, 0.0, 1.0)),
                parent_frame=ConstraintFrame(position_metres=(0.0, 0.0, 0.0), rotation_xyzw=(0.0, 0.0, 0.0, 1.0)),
            ),
        ),
    )
    return merge_robot_spec(config, topology)


def _shapes() -> ObservationShapeTable:
    return ObservationShapeTable(
        {
            ObsType.BODY_POSE: (7,),
            ObsType.BODY_LINEAR_VELOCITY: (3,),
            ObsType.CONTACT_FORCE: (1,),
            ObsType.GROUND_CLEARANCE: (1,),
            ObsType.JOINT_POSITION: (1,),
            ObsType.JOINT_VELOCITY: (1,),
        }
    )


def _ctx(
    *,
    rows: int = 2,
    transition_state: dict[str, torch.Tensor] | None = None,
    raw_state: dict[str, torch.Tensor] | None = None,
    policy_actions: torch.Tensor | None = None,
    previous_policy_actions: torch.Tensor | None = None,
    physical_command: dict[str, torch.Tensor] | None = None,
    transition_dt: float = 0.02,
    slot_ids: torch.Tensor | None = None,
) -> StepContext:
    state = transition_state or {}
    return StepContext(
        raw_state=raw_state or state,
        transition_state=state,
        policy_actions=torch.zeros((rows, 2)) if policy_actions is None else policy_actions,
        previous_policy_actions=(
            torch.zeros((rows, 2)) if previous_policy_actions is None else previous_policy_actions
        ),
        physical_command=PhysicalCommandBatch(physical_command or {}),
        state_valid=torch.ones(rows, dtype=torch.bool),
        slot_fault_code=torch.zeros(rows, dtype=torch.uint16),
        episode_steps=torch.ones(rows, dtype=torch.long),
        transition_dt=transition_dt,
        slot_ids=slot_ids,
    )


# ---------------------------------------------------------------------------
# Workstream 1: Repaired & expanded terminations and rewards + stateful reset
# ---------------------------------------------------------------------------


def test_terminations_contact_force_scalar_and_vector_and_ground_clearance() -> None:
    assert "time_out_seconds" in term_lib.__all__
    spec = _biped_spec()
    base = RobotEntityCfg(body_names="base")
    base.resolve(spec)
    feet = RobotEntityCfg(body_names=("foot_l", "foot_r"))
    feet.resolve(spec)

    # 1-D scalar UE contact forces (boundary == threshold does not fire)
    ctx_scalar = _ctx(
        rows=2,
        transition_state={
            "robot.body.base.contact_force": torch.tensor([[1.0], [1.01]]),
            "robot.body.base.ground_clearance": torch.tensor([[0.10], [0.09]]),
        },
    )
    assert term_lib.contact_force_exceeds(ctx_scalar, entity=base, threshold_n=1.0).tolist() == [
        False,
        True,
    ]
    assert term_lib.ground_clearance_below(ctx_scalar, entity=base, minimum_m=0.10).tolist() == [
        False,
        True,
    ]

    # Multi-body 1-D scalar contact forces
    ctx_multi = _ctx(
        rows=2,
        transition_state={
            "robot.body.foot_l.contact_force": torch.tensor([[0.2], [0.1]]),
            "robot.body.foot_r.contact_force": torch.tensor([[0.4], [2.5]]),
        },
    )
    assert term_lib.contact_force_exceeds(ctx_multi, entity=feet, threshold_n=1.0).tolist() == [
        False,
        True,
    ]


def test_reward_lib_new_locomotion_terms_and_pd_effort_fallback() -> None:
    spec = _biped_spec()
    joints = RobotEntityCfg(joint_names=("hip_l", "hip_r"))
    joints.resolve(spec)
    feet = RobotEntityCfg(body_names=("foot_l", "foot_r"))
    feet.resolve(spec)

    ctx = _ctx(
        rows=2,
        transition_state={
            "robot.joint.hip_l.joint_position": torch.tensor([[0.5], [0.95]]),
            "robot.joint.hip_r.joint_position": torch.tensor([[-0.2], [-0.95]]),
            "robot.joint.hip_l.joint_velocity": torch.tensor([[1.0], [0.0]]),
            "robot.joint.hip_r.joint_velocity": torch.tensor([[0.0], [0.0]]),
            "robot.body.foot_l.contact_force": torch.tensor([[5.0], [0.0]]),
            "robot.body.foot_r.contact_force": torch.tensor([[0.0], [2.0]]),
            "robot.body.foot_l.body_linear_velocity": torch.tensor([[3.0, 4.0, 9.0], [1.0, 0.0, 0.0]]),
            "robot.body.foot_r.body_linear_velocity": torch.tensor([[2.0, 0.0, 0.0], [0.0, 2.0, 5.0]]),
            "velocity": torch.tensor([[0.0, 0.0, 0.0], [0.5, 0.0, 0.0]]),
        },
        policy_actions=torch.tensor([[1.0, -2.0], [0.5, 0.5]]),
        physical_command={ROBOT_ACTUATOR_TARGET_FIELD: torch.tensor([[0.5, -0.2], [1.5, -0.95]])},
    )

    # Defaults from actuators: (0.2, -0.2)
    assert rew_lib.joint_deviation_l1(ctx, entity=joints).tolist() == pytest.approx([0.3, 1.5])
    assert rew_lib.joint_deviation_l2(ctx, entity=joints).tolist() == pytest.approx([0.09, 0.75**2 + 0.75**2])
    # Soft limits: [-1, 1] * 0.9 -> [-0.9, 0.9]; row 0 inside, row 1 violates both by 0.05
    assert rew_lib.joint_pos_limits(ctx, entity=joints, soft_limit_factor=0.9).tolist() == pytest.approx([0.0, 0.1])
    # Undesired contacts > 1.0 N
    assert rew_lib.undesired_contacts(ctx, entity=feet, threshold_n=1.0).tolist() == pytest.approx([1.0, 1.0])
    # Stand-still gated by command speed <= 0.05
    assert rew_lib.stand_still_joint_deviation(
        ctx, entity=joints, command_channel="velocity", command_threshold=0.05
    ).tolist() == pytest.approx([0.3, 0.0])
    # Feet slide: row 0 foot_l in contact with planar speed 5.0; row 1 foot_r in contact with speed 2.0
    assert rew_lib.feet_slide(ctx, entity=feet, contact_threshold=0.5).tolist() == pytest.approx([5.0, 2.0])
    # Action L2
    assert rew_lib.action_l2(ctx).tolist() == pytest.approx([5.0, 0.5])
    # PD effort fallback: row 0: hip_l kp*(0.5-0.5)-kd*1=-2, hip_r=0 -> 4.0
    # row 1: hip_l kp*(1.5-0.95)=11 clamped to 10 -> 100.0, hip_r=0
    assert rew_lib.joint_torque_l2(ctx, entity=joints).tolist() == pytest.approx([4.0, 100.0])

    # is_terminated_term
    term_res = TerminationResult(
        terminated=torch.tensor([True, False]),
        truncated=torch.tensor([False, True]),
        reason={"fall": torch.tensor([True, False]), "timeout": torch.tensor([False, True])},
    )
    assert rew_lib.is_terminated_term(ctx, terminations=term_res, term_name="fall").tolist() == [1.0, 0.0]
    with pytest.raises(ConfigError):
        rew_lib.is_terminated_term(ctx, terminations=term_res, term_name="missing")


def test_stateful_feet_air_time_and_manager_reset_with_sparse_slots() -> None:
    spec = _biped_spec()
    feet = RobotEntityCfg(body_names=("foot_l", "foot_r"))
    air_time = rew_lib.FeetAirTime(batch_size=2)
    manager = RewardManager(
        RewardCfg(
            reference_dt_s=0.02,
            terms={
                "air_time": RewTermCfg(
                    func=air_time,
                    weight=2.0,
                    time_mode="transition",
                    params={
                        "entity": feet,
                        "threshold_s": 0.05,
                        "command_channel": "velocity",
                    },
                )
            },
        ),
        spec,
        batch_size=2,
        device="cpu",
    )
    alive = TerminationResult(
        terminated=torch.zeros(2, dtype=torch.bool),
        truncated=torch.zeros(2, dtype=torch.bool),
        reason={},
    )
    # Step 1 & 2: both feet in air for dt=0.04 each -> air_time = 0.08s
    for _ in range(2):
        ctx_air = _ctx(
            rows=2,
            transition_dt=0.04,
            transition_state={
                "robot.body.foot_l.contact_force": torch.tensor([[0.0], [0.0]]),
                "robot.body.foot_r.contact_force": torch.tensor([[0.0], [0.0]]),
                "velocity": torch.tensor([[0.5, 0.0, 0.0], [0.5, 0.0, 0.0]]),
            },
        )
        assert manager.compute(ctx_air, alive).tolist() == pytest.approx([0.0, 0.0])

    # Reset slot 0 only -> slot 0 air time cleared, slot 1 keeps 0.08s
    manager.reset(torch.tensor([True, False]))

    # Step 3: sparse step for slot 1 landing foot_l -> reward = weight(2.0) * (0.08 - 0.05) = 0.06
    ctx_land = _ctx(
        rows=1,
        transition_dt=0.02,
        slot_ids=torch.tensor([1], dtype=torch.long),
        transition_state={
            "robot.body.foot_l.contact_force": torch.tensor([[5.0]]),
            "robot.body.foot_r.contact_force": torch.tensor([[0.0]]),
            "velocity": torch.tensor([[0.5, 0.0, 0.0]]),
        },
    )
    alive_1 = TerminationResult(
        terminated=torch.zeros(1, dtype=torch.bool),
        truncated=torch.zeros(1, dtype=torch.bool),
        reason={},
    )
    assert manager.compute(ctx_land, alive_1).tolist() == pytest.approx([0.06])


def test_termination_manager_resets_stateful_term() -> None:
    spec = _biped_spec()
    resets: list[list[bool]] = []

    class _StatefulDone:
        def __call__(self, ctx: StepContext) -> torch.Tensor:
            return torch.zeros(ctx.episode_steps.shape[0], dtype=torch.bool)

        def reset(self, mask: torch.Tensor) -> None:
            resets.append(mask.tolist())

    manager = TerminationManager(
        TerminationCfg(terms={"custom": DoneTermCfg(func=_StatefulDone())}),
        spec,
    )
    manager.reset(torch.tensor([True, False]))
    assert resets == [[True, False]]


# ---------------------------------------------------------------------------
# Workstream 2: Declarative observation noise & privileged critic export purity
# ---------------------------------------------------------------------------


def test_observation_manager_noise_and_policy_only_export_plan() -> None:
    spec = _biped_spec()
    cfg = ObservationCfg(
        groups={
            "policy": ObsGroupCfg(
                enable_corruption=True,
                terms={
                    "hip_pos": ObsTermCfg(
                        op="select",
                        params={"field": "robot.joint.hip_l.joint_position"},
                        noise=GaussianNoiseCfg(mean=0.0, std=0.25, operation="add"),
                    ),
                    "hip_vel": ObsTermCfg(
                        op="select",
                        params={"field": "robot.joint.hip_l.joint_velocity"},
                        noise=UniformNoiseCfg(n_min=-0.5, n_max=0.5, operation="add"),
                    ),
                },
            ),
            "critic": ObsGroupCfg(
                enable_corruption=False,
                terms={
                    "base_force": ObsTermCfg(
                        op="select",
                        params={"field": "robot.body.base.contact_force"},
                    )
                },
                members=("hip_pos", "hip_vel", "base_force"),
            ),
        }
    )
    manager = ObservationManager(cfg, spec, policy_width=2, observation_shapes=_shapes())

    # Export plan is strictly policy-only and has no privileged critic fields
    assert set(manager.plan.groups) == {"policy"}
    assert "robot.body.base.contact_force" not in manager.plan.state_requirements
    assert set(manager.runtime_plan.groups) == {"policy", "critic"}

    raw_state = {
        "robot.joint.hip_l.joint_position": torch.tensor([[0.3], [0.4]]),
        "robot.joint.hip_l.joint_velocity": torch.tensor([[1.0], [-1.0]]),
        "robot.body.base.contact_force": torch.tensor([[12.0], [0.0]]),
    }
    clean = manager.compute_raw(raw_state, {})
    assert torch.equal(clean["critic"][:, :2], clean["policy"])
    assert torch.equal(clean["critic"][:, 2:], torch.tensor([[12.0], [0.0]]))

    # Enable training-only corruption -> policy noisy, critic clean, export plan matches clean policy
    manager.enable_corruption(torch.Generator().manual_seed(7))
    assert manager.corruption_enabled
    noisy = manager.compute_raw(raw_state, {})
    assert not torch.equal(noisy["policy"], clean["policy"])
    assert torch.equal(noisy["critic"], clean["critic"])

    exported = PlanExecutor(manager.plan).execute(PlanInputs(raw_state=raw_state, commands={}))
    assert torch.equal(exported["policy"], clean["policy"])


# ---------------------------------------------------------------------------
# Workstream 3: Reusable commands, parameter curricula, and reset events
# ---------------------------------------------------------------------------


def test_uniform_velocity_and_pose2d_commands() -> None:
    vel_cmd = cmd_lib.UniformVelocityCommand(
        cfg=cmd_lib.UniformVelocityCommandCfg(
            lin_vel_x=(0.5, 1.0),
            lin_vel_y=(0.0, 0.0),
            ang_vel_z=(-1.0, 1.0),
            heading=(math.pi / 2.0, math.pi / 2.0),
            heading_command=True,
            heading_control_stiffness=1.0,
            rel_standing_envs=0.0,
            rel_heading_envs=1.0,
            resampling_time_range=(0.5, 0.5),
        ),
        batch_size=2,
        run_seed=42,
    )
    pose_zero = {"robot.body.base.body_pose": torch.tensor([[0.0, 0.0, 0.5, 0.0, 0.0, 0.0, 1.0]] * 2)}
    vel_cmd.reset(torch.tensor([True, True]), pose_zero)
    v0 = vel_cmd.current()["velocity"].clone()
    assert torch.all(v0[:, 0] >= 0.5) and torch.all(v0[:, 0] <= 1.0)
    # heading target pi/2 vs current 0 -> clamped to max ang_vel_z = 1.0
    assert v0[:, 2].tolist() == pytest.approx([1.0, 1.0])

    # Advance timer past 0.5s -> triggers resample
    vel_cmd.note_control_dt(0.6)
    vel_cmd.update(pose_zero)
    v1 = vel_cmd.current()["velocity"]
    assert not torch.equal(v0[:, 0], v1[:, 0])

    # Pose2dCommand transforms world target into rotated body frame
    pose_cmd = cmd_lib.Pose2dCommand(
        cfg=cmd_lib.Pose2dCommandCfg(pos_x=(1.0, 1.0), pos_y=(0.0, 0.0), heading=(0.0, 0.0)),
        batch_size=1,
        run_seed=0,
    )
    # Robot at origin facing +Y (yaw = +pi/2 -> quat z=sin(pi/4), w=cos(pi/4))
    s = math.sin(math.pi / 4.0)
    pose_rot = {"robot.body.base.body_pose": torch.tensor([[0.0, 0.0, 0.5, 0.0, 0.0, s, s]])}
    pose_cmd.reset(torch.tensor([True]), pose_rot)
    body_target = pose_cmd.current()["pose_2d"][0]
    # World (+1, 0) in +Y-facing body frame is (0, -1), dheading = -pi/2
    assert body_target[0].item() == pytest.approx(0.0, abs=1e-5)
    assert body_target[1].item() == pytest.approx(-1.0, abs=1e-5)
    assert body_target[2].item() == pytest.approx(-math.pi / 2.0, abs=1e-5)


def test_dynamic_curriculum_weight_and_param_scheduling_with_checkpoint() -> None:
    spec = _biped_spec()
    reward_mgr = RewardManager(
        RewardCfg(
            terms={
                "act": RewTermCfg(func=rew_lib.action_l2, weight=-0.1),
            }
        ),
        spec,
        batch_size=2,
        device="cpu",
    )
    weight_term = curr_lib.ModifyRewardWeightTerm(
        reward_manager=reward_mgr,
        term_name="act",
        start_step=0,
        end_step=4,
        start_weight=-0.1,
        end_weight=-0.5,
    )
    param_term = curr_lib.ModifyTermCfgTerm(
        manager=reward_mgr,
        term_name="act",
        param_name="weight",
        num_steps=10,
        value=-1.0,
    )
    curr_mgr = CurriculumManager({"ramp": weight_term})
    step = CurriculumStep(
        transition_state={},
        metrics={},
        state_valid=torch.ones(2, dtype=torch.bool),
        terminated=torch.zeros(2, dtype=torch.bool),
        truncated=torch.zeros(2, dtype=torch.bool),
        episode_lengths=torch.ones(2, dtype=torch.long),
        transition_dt=0.02,
        command_velocity=torch.zeros((2, 2)),
    )
    curr_mgr.update(step)
    curr_mgr.update(step)
    assert reward_mgr.term_weight("act") == pytest.approx(-0.3)

    saved = curr_mgr.state_dict()
    curr_mgr.update(step)
    curr_mgr.update(step)
    assert reward_mgr.term_weight("act") == pytest.approx(-0.5)

    curr_mgr.load_state_dict(saved)
    assert reward_mgr.term_weight("act") == pytest.approx(-0.3)

    # Also verify threshold ModifyTermCfgTerm
    for _ in range(10):
        param_term.update(step)
    assert reward_mgr.term_weight("act") == pytest.approx(-1.0)


def test_declarative_reset_events_pack_and_chain_robot_spec_reset() -> None:
    spec = _biped_spec()
    bridge = event_lib.RecordingEventBridge()
    mask = torch.tensor([True, False])
    gen = torch.Generator().manual_seed(123)

    event_lib.reset_root_state_uniform(
        bridge,
        mask,
        robot_spec=spec,
        pose_range={"x": (0.5, 0.5), "yaw": (math.pi / 2.0, math.pi / 2.0)},
        velocity_range={"x": (0.2, 0.2)},
        generator=gen,
    )
    event_lib.reset_joints_by_offset(
        bridge,
        mask,
        robot_spec=spec,
        position_range=(2.0, 2.0),  # clamped to upper_limit=1.0
        velocity_range=(0.1, 0.1),
        generator=gen,
    )
    assert bridge.robot_reset_values is not None
    # Root x = 0.0 + 0.5 = 0.5, quat is unit norm, root vx = 0.2
    assert bridge.robot_reset_values[0, 0].item() == pytest.approx(0.5)
    quat = bridge.robot_reset_values[0, 3:7]
    assert torch.linalg.vector_norm(quat).item() == pytest.approx(1.0, abs=1e-5)
    assert bridge.robot_reset_values[0, 7].item() == pytest.approx(0.2)
    # Joint positions clamped to upper_limit=1.0 for slot 0, untouched ref for slot 1
    assert bridge.robot_reset_values[0, 13].item() == pytest.approx(1.0)
    assert bridge.robot_reset_values[1, 13].item() == pytest.approx(0.2)

    # Scale mode
    bridge2 = event_lib.RecordingEventBridge()
    event_lib.reset_joints_by_scale(
        bridge2,
        torch.tensor([True, True]),
        robot_spec=spec,
        position_range=(0.5, 0.5),
        generator=torch.Generator().manual_seed(0),
    )
    assert bridge2.robot_reset_values is not None
    assert bridge2.robot_reset_values[0, 13].item() == pytest.approx(0.1)
    assert bridge2.robot_reset_values[0, 14].item() == pytest.approx(-0.1)


def test_command_lib_terms_inherit_command_term_and_resize() -> None:
    from uerl.core.mdp.managers.command import CommandTerm

    vel_cmd = cmd_lib.UniformVelocityCommand(cfg=cmd_lib.UniformVelocityCommandCfg(), batch_size=2)
    pose_cmd = cmd_lib.Pose2dCommand(cfg=cmd_lib.Pose2dCommandCfg(), batch_size=2)

    assert isinstance(vel_cmd, CommandTerm)
    assert isinstance(pose_cmd, CommandTerm)
    assert vel_cmd.command.shape == (2, 3)
    assert pose_cmd.command.shape == (2, 3)

    vel_cmd.compute(0.02)
    pose_cmd.compute(0.02)
    vel_cmd.reset()
    pose_cmd.reset()

    vel_resized = vel_cmd.with_batch_size(4)
    pose_resized = pose_cmd.with_batch_size(3)
    assert vel_resized.command.shape == (4, 3)
    assert pose_resized.command.shape == (3, 3)
    assert vel_cmd.with_batch_size(2) is vel_cmd
    assert pose_cmd.with_batch_size(2) is pose_cmd


def test_observation_lib_fragments_compose_and_reject_duplicates() -> None:
    from uerl.core.mdp.lib import observations as obs_lib
    from uerl.errors import ConfigError

    terms = obs_lib.compose_obs_terms(
        obs_lib.body_pose("base_link"),
        obs_lib.base_lin_vel_b("base_link"),
        obs_lib.base_ang_vel_b("base_link"),
        obs_lib.projected_gravity_b(),
        obs_lib.generated_commands("velocity", 3),
        obs_lib.joint_pos_rel(("hip", "knee"), {"hip": 0.1, "knee": -0.2}),
        obs_lib.joint_vel(("hip", "knee")),
        obs_lib.last_action(width=2),
        obs_lib.body_contacts(("foot_l", "foot_r")),
    )
    assert terms["pose"].params == {"field": "robot.body.base_link.body_pose"}
    assert terms["lin_vel_b"].inputs == ("quat", "lin_vel_w")
    assert terms["joint_pos_rel"].params == {"default": (0.1, -0.2)}
    assert terms["prev_action"].params == {"width": 2}
    assert terms["contacts"].inputs == ("contact_foot_l", "contact_foot_r")

    with pytest.raises(ConfigError) as duplicate:
        obs_lib.compose_obs_terms(obs_lib.last_action(width=2), obs_lib.last_action(width=2))
    assert duplicate.value.code == "CONFIG_OUT_OF_RANGE"
