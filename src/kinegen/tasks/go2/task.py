"""Unitree Go2 DirectTask, velocity command source, MDP terms, and evaluator."""

from __future__ import annotations

import math
from collections.abc import Mapping
from dataclasses import dataclass, field, replace
from pathlib import Path
from typing import Any, cast, final

import torch
from typing_extensions import override

from kinegen.assets.robots.go2 import GO2_FEET_GROUPS, GO2_JOINTS
from kinegen.core.config.entity import RobotEntityCfg
from kinegen.core.config.robot import RobotSpec
from kinegen.core.direct.manager_task import ManagerBasedTask
from kinegen.core.direct.robot_action import ROBOT_ACTUATOR_TARGET_FIELD
from kinegen.core.direct.robot_observation import ObservationShapeTable
from kinegen.core.direct.task import CommandSource, DirectTaskCfg
from kinegen.core.direct.types import SessionSchema, StepContext, TerminationResult
from kinegen.core.mdp import lib as mdp
from kinegen.core.mdp.lib import metrics as mdp_metrics
from kinegen.core.mdp.terms import (
    ActionCfg,
    ActionTermCfg,
    DoneTermCfg,
    ObservationCfg,
    ObsGroupCfg,
    ObsTermCfg,
    RewardCfg,
    RewTermCfg,
    TerminationCfg,
    UniformNoiseCfg,
)
from kinegen.errors import ConfigError
from kinegen.policy.artifact import ControlChannelSpec, ControlInterface, LocomotionMapping
from kinegen.tasks.evaluation import EvaluationSummary, TaskEvaluator
from kinegen.tasks.go2.config import (
    SCAN,
    Go2CommandConfig,
    Go2ObservationNoiseConfig,
    Go2TaskConfig,
)

_BASE_CONTACT_FIELD = "robot.body.base.contact_force"
_FOOT_CONTACT_FIELDS = tuple(f"robot.body.{name.lower()}_calf.contact_force" for name in ("FL", "FR", "RL", "RR"))


def _quat_heading(q: torch.Tensor) -> torch.Tensor:
    x, y, z, w = q.unbind(-1)
    return torch.atan2(2 * (w * z + x * y), 1 - 2 * (y.square() + z.square()))


def _wrap_angle(angle: torch.Tensor) -> torch.Tensor:
    return torch.remainder(angle + math.pi, 2.0 * math.pi) - math.pi


def _published_command(ctx: StepContext) -> torch.Tensor:
    value = ctx.transition_state.get("velocity")
    if value is None:
        raise ConfigError(
            "missing published command channel 'velocity'",
            code="CONFIG_MISSING_FIELD",
            path="velocity",
        )
    return value.reshape(value.shape[0], -1)


def _slot_index(ctx: StepContext, batch_size: int) -> torch.Tensor | None:
    if ctx.slot_ids is None or ctx._all_slots_contiguous:
        return None
    if int(ctx.slot_ids.numel()) == batch_size and bool(
        torch.equal(ctx.slot_ids, torch.arange(batch_size, device=ctx.slot_ids.device, dtype=ctx.slot_ids.dtype))
    ):
        return None
    return ctx.slot_ids.to(dtype=torch.long)


def _require_base_pose(raw_state: Mapping[str, torch.Tensor]) -> torch.Tensor:
    pose = raw_state.get("robot.body.base.body_pose")
    if pose is None:
        raise ConfigError(
            "Go2 velocity commands require 'robot.body.base.body_pose'",
            code="CONFIG_MISSING_FIELD",
            path="robot.body.base.body_pose",
        )
    return pose.reshape(pose.shape[0], -1)


@dataclass(slots=True)
class Go2VelocityCommandSource:
    """Isaac-Lab-matched uniform velocity and heading command channel for Go2."""

    config: Go2CommandConfig
    batch_size: int
    device: str | torch.device = "cpu"
    run_seed: int = 42
    _generator: torch.Generator = field(init=False, repr=False)
    _velocity: torch.Tensor = field(init=False, repr=False)
    _sampled_xy: torch.Tensor = field(init=False, repr=False)
    _sampled_yaw: torch.Tensor = field(init=False, repr=False)
    _target_heading: torch.Tensor = field(init=False, repr=False)
    _standing: torch.Tensor = field(init=False, repr=False)
    _time_left: torch.Tensor = field(init=False, repr=False)
    _pending_dt: float | None = field(init=False, repr=False, default=None)

    def __post_init__(self) -> None:
        self._generator = torch.Generator(device="cpu").manual_seed(int(self.run_seed))
        self._velocity = torch.zeros((self.batch_size, 3), dtype=torch.float32, device=self.device)
        self._sampled_xy = torch.zeros((self.batch_size, 2), dtype=torch.float32, device=self.device)
        self._sampled_yaw = torch.zeros(self.batch_size, dtype=torch.float32, device=self.device)
        self._target_heading = torch.zeros(self.batch_size, dtype=torch.float32, device=self.device)
        self._standing = torch.zeros(self.batch_size, dtype=torch.bool, device=self.device)
        self._time_left = torch.zeros(self.batch_size, dtype=torch.float32, device=self.device)
        self._pending_dt = None

    def channels(self) -> Mapping[str, int]:
        return {"velocity": 3}

    def current(self) -> Mapping[str, torch.Tensor]:
        return {"velocity": self._velocity}

    def note_control_dt(self, dt: float) -> None:
        if not math.isfinite(dt) or dt < 0.0:
            raise ConfigError(
                f"control frame dt must be finite and non-negative, got {dt}",
                code="CONFIG_OUT_OF_RANGE",
                path="dt",
            )
        self._pending_dt = float(dt)

    def _uniform(self, low: float, high: float, count: int) -> torch.Tensor:
        if low == high:
            return torch.full((count,), float(low), dtype=torch.float32, device=self.device)
        draw = torch.empty((count,), dtype=torch.float32)
        draw.uniform_(float(low), float(high), generator=self._generator)
        return draw.to(device=self.device)

    def _sample_rows(self, mask: torch.Tensor) -> None:
        count = int(mask.sum().item())
        if count == 0:
            return
        cfg = self.config
        vx = self._uniform(cfg.lin_vel_x_min, cfg.lin_vel_x_max, count)
        vy = self._uniform(cfg.lin_vel_y_min, cfg.lin_vel_y_max, count)
        wz = self._uniform(cfg.ang_vel_z_min, cfg.ang_vel_z_max, count)
        heading = self._uniform(cfg.heading_min, cfg.heading_max, count)
        standing = self._uniform(0.0, 1.0, count) <= cfg.standing_probability
        self._sampled_xy[mask, 0] = vx
        self._sampled_xy[mask, 1] = vy
        self._sampled_yaw[mask] = wz
        self._target_heading[mask] = heading
        self._standing[mask] = standing
        self._time_left[mask] = float(cfg.resampling_time_s)

    def _refresh_velocity(self, pose: torch.Tensor) -> None:
        cfg = self.config
        velocity = torch.empty((pose.shape[0], 3), dtype=torch.float32, device=self.device)
        velocity[:, :2] = self._sampled_xy
        if cfg.heading_command:
            yaw = _quat_heading(pose[:, 3:7].to(device=self.device, dtype=torch.float32))
            error = _wrap_angle(self._target_heading - yaw)
            velocity[:, 2] = torch.clamp(
                error * cfg.heading_control_stiffness,
                cfg.ang_vel_z_min,
                cfg.ang_vel_z_max,
            )
        else:
            velocity[:, 2] = self._sampled_yaw
        velocity[self._standing] = 0.0
        self._velocity = velocity

    def reset(self, reset_mask: torch.Tensor, post_reset_state: Mapping[str, torch.Tensor]) -> None:
        mask = reset_mask.to(device=self.device, dtype=torch.bool).reshape(-1)
        if mask.numel() != self.batch_size:
            raise ConfigError("reset_mask length must match batch_size", code="CONFIG_OUT_OF_RANGE", path="reset_mask")
        self._sample_rows(mask)
        pose = _require_base_pose(post_reset_state)
        self._refresh_velocity(pose)

    def update(self, raw_state: Mapping[str, torch.Tensor]) -> None:
        pose = _require_base_pose(raw_state)
        dt = self._pending_dt
        self._pending_dt = None
        if dt is not None and dt > 0.0:
            self._time_left -= dt
            due = self._time_left <= 0.0
            if bool(due.any()):
                self._sample_rows(due)
        self._refresh_velocity(pose)

    def refresh(self, raw_state: Mapping[str, torch.Tensor]) -> None:
        self.update(raw_state)


@dataclass(slots=True)
class _Go2StepTrackers:
    """Mutable per-slot contact air-time and previous joint velocity state."""

    batch_size: int
    device: str | torch.device
    num_joints: int = len(GO2_JOINTS)
    num_feet: int = len(GO2_FEET_GROUPS)
    air_time: torch.Tensor = field(init=False)
    last_air_time: torch.Tensor = field(init=False)
    contact_time: torch.Tensor = field(init=False)
    prev_joint_vel: torch.Tensor = field(init=False)

    def __post_init__(self) -> None:
        self.air_time = torch.zeros((self.batch_size, self.num_feet), dtype=torch.float32, device=self.device)
        self.last_air_time = torch.zeros_like(self.air_time)
        self.contact_time = torch.zeros_like(self.air_time)
        self.prev_joint_vel = torch.zeros((self.batch_size, self.num_joints), dtype=torch.float32, device=self.device)

    def resize(self, batch_size: int) -> None:
        if batch_size == self.batch_size:
            return
        self.batch_size = batch_size
        self.__post_init__()

    def reset_slots(self, reset_mask: torch.Tensor, post_reset_state: Mapping[str, torch.Tensor]) -> None:
        mask = reset_mask.to(device=self.device, dtype=torch.bool).reshape(-1)
        self.air_time[mask] = 0.0
        self.last_air_time[mask] = 0.0
        self.contact_time[mask] = 0.0
        if all(f"robot.joint.{j.lower()}.joint_velocity" in post_reset_state for j in GO2_JOINTS):
            jv = _concat_joint_field(post_reset_state, "joint_velocity").to(device=self.device, dtype=torch.float32)
            self.prev_joint_vel[mask] = jv[mask]
        else:
            self.prev_joint_vel[mask] = 0.0


def _concat_joint_field(state: Mapping[str, torch.Tensor], semantic: str) -> torch.Tensor:
    cols = [state[f"robot.joint.{joint.lower()}.{semantic}"].reshape(-1, 1) for joint in GO2_JOINTS]
    return torch.cat(cols, dim=1)


def _foot_forces(state: Mapping[str, torch.Tensor]) -> torch.Tensor:
    return torch.cat([state[name].reshape(-1, 1) for name in _FOOT_CONTACT_FIELDS], dim=1)


def _base_contact_exceeds(ctx: StepContext, *, threshold_n: float) -> torch.Tensor:
    return ctx.transition_state[_BASE_CONTACT_FIELD].reshape(-1) > threshold_n


def _track_lin_vel_xy_exp(ctx: StepContext, *, entity: RobotEntityCfg, std: float) -> torch.Tensor:
    vel_b = mdp_metrics.body_lin_vel_b(ctx, entity=entity)
    cmd = _published_command(ctx)
    err_sq = (vel_b[:, :2] - cmd[:, :2]).square().sum(dim=1)
    return torch.exp(-err_sq / (std * std))


def _track_ang_vel_z_exp(ctx: StepContext, *, entity: RobotEntityCfg, std: float) -> torch.Tensor:
    ang_b = mdp_metrics.body_ang_vel_b(ctx, entity=entity)
    cmd = _published_command(ctx)
    err_sq = (ang_b[:, 2] - cmd[:, 2]).square()
    return torch.exp(-err_sq / (std * std))


def _lin_vel_z_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    vel_b = mdp_metrics.body_lin_vel_b(ctx, entity=entity)
    return vel_b[:, 2].square()


def _ang_vel_xy_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    ang_b = mdp_metrics.body_ang_vel_b(ctx, entity=entity)
    return ang_b[:, :2].square().sum(dim=1)


def _flat_orientation_l2(ctx: StepContext, *, entity: RobotEntityCfg) -> torch.Tensor:
    pose = ctx.transition_state[f"{entity.body_field_names[0]}.body_pose"].reshape(-1, 7)
    x, y, z, w = pose[:, 3:7].unbind(dim=1)
    gx = 2.0 * (w * y - x * z)
    gy = -2.0 * (w * x + y * z)
    return gx.square() + gy.square()


def _dof_torques_l2(
    ctx: StepContext,
    *,
    stiffness: float,
    damping: float,
    effort_limit: float,
) -> torch.Tensor:
    q = _concat_joint_field(ctx.transition_state, "joint_position")
    dq = _concat_joint_field(ctx.transition_state, "joint_velocity")
    target = ctx.physical_command[ROBOT_ACTUATOR_TARGET_FIELD]
    torque = torch.clamp(stiffness * (target - q) - damping * dq, -effort_limit, effort_limit)
    return torque.square().sum(dim=1)


def _dof_acc_l2(ctx: StepContext, *, trackers: _Go2StepTrackers, default_dt: float) -> torch.Tensor:
    dq = _concat_joint_field(ctx.transition_state, "joint_velocity")
    dt = max(float(ctx.transition_dt if ctx.transition_dt is not None else default_dt), 1e-6)
    slots = _slot_index(ctx, trackers.batch_size)
    prev_vel = (
        trackers.prev_joint_vel if slots is None else trackers.prev_joint_vel[slots.to(trackers.prev_joint_vel.device)]
    )
    acc = (dq - prev_vel.to(device=dq.device, dtype=dq.dtype)) / dt
    return acc.square().sum(dim=1)


def _feet_air_time_reward(
    ctx: StepContext,
    *,
    trackers: _Go2StepTrackers,
    default_dt: float,
    force_threshold: float,
    air_threshold: float,
    moving_threshold: float,
) -> torch.Tensor:
    dt = float(ctx.transition_dt if ctx.transition_dt is not None else default_dt)
    forces = _foot_forces(ctx.transition_state)
    in_contact = forces > force_threshold
    slots = _slot_index(ctx, trackers.batch_size)
    raw_air = trackers.air_time if slots is None else trackers.air_time[slots.to(trackers.air_time.device)]
    raw_last = (
        trackers.last_air_time if slots is None else trackers.last_air_time[slots.to(trackers.last_air_time.device)]
    )
    air_time = raw_air.to(device=forces.device, dtype=forces.dtype)
    first_contact = in_contact & (air_time > 0.0)
    last_air = torch.where(first_contact, air_time + dt, raw_last.to(device=forces.device, dtype=forces.dtype))
    reward = ((last_air - air_threshold) * first_contact.to(dtype=forces.dtype)).sum(dim=1)
    cmd = _published_command(ctx)
    moving = torch.linalg.vector_norm(cmd[:, :2], dim=1) > moving_threshold
    return cast(torch.Tensor, reward * moving.to(dtype=forces.dtype))


def build_go2_observation_cfg(
    robot_spec: RobotSpec, noise: Go2ObservationNoiseConfig | None = None, *, rough: bool = False
) -> ObservationCfg:
    """Build Go2's 48-D flat or 235-D rough observation graph."""

    defaults_by_joint = {joint.name: joint.default_position for joint in robot_spec.topology.joints}
    defaults_by_joint.update({actuator.joint: actuator.default_pos for actuator in robot_spec.actuators})

    terms: dict[str, ObsTermCfg] = {
        "pose": ObsTermCfg(op="select", params={"field": "robot.body.base.body_pose"}),
        "lin_vel_w": ObsTermCfg(op="select", params={"field": "robot.body.base.body_linear_velocity"}),
        "ang_vel_w": ObsTermCfg(op="select", params={"field": "robot.body.base.body_angular_velocity"}),
        "quat": ObsTermCfg(op="slice", inputs=("pose",), params={"start": 3, "width": 4}),
        "lin_vel_b": ObsTermCfg(op="rotate_inverse", inputs=("quat", "lin_vel_w")),
        "ang_vel_b": ObsTermCfg(op="rotate_inverse", inputs=("quat", "ang_vel_w")),
        "gravity_b": ObsTermCfg(op="projected_gravity", inputs=("quat",), params={"gravity": (0.0, 0.0, -1.0)}),
        "velocity_cmd": ObsTermCfg(op="command", params={"channel": "velocity", "width": 3}),
    }
    jp_slots: list[str] = []
    jv_slots: list[str] = []
    for joint in GO2_JOINTS:
        low = joint.lower()
        jp_name = f"jp_{low}"
        jv_name = f"jv_{low}"
        terms[jp_name] = ObsTermCfg(op="select", params={"field": f"robot.joint.{low}.joint_position"})
        terms[jv_name] = ObsTermCfg(op="select", params={"field": f"robot.joint.{low}.joint_velocity"})
        jp_slots.append(jp_name)
        jv_slots.append(jv_name)
    terms["joint_pos"] = ObsTermCfg(op="concat", inputs=tuple(jp_slots))
    terms["joint_pos_rel"] = ObsTermCfg(
        op="joint_pos_rel",
        inputs=("joint_pos",),
        params={"default": tuple(defaults_by_joint[joint] for joint in GO2_JOINTS)},
    )
    terms["joint_vel"] = ObsTermCfg(op="concat", inputs=tuple(jv_slots))
    terms["prev_action"] = ObsTermCfg(op="previous_action", params={"width": len(robot_spec.actuators)})
    if rough:
        terms["clearance"] = ObsTermCfg(op="select", params={"field": SCAN.fields[0].name})
        terms["terrain"] = ObsTermCfg(op="offset", inputs=("clearance",), params={"bias": -0.5}, clip=(-1.0, 1.0))

    members = (
        "lin_vel_b",
        "ang_vel_b",
        "gravity_b",
        "velocity_cmd",
        "joint_pos_rel",
        "joint_vel",
        "prev_action",
        *(("terrain",) if rough else ()),
    )
    if noise is not None:
        for name in ("lin_vel_b", "ang_vel_b", "gravity_b", "joint_pos_rel", "joint_vel", "terrain"):
            if name not in terms:
                continue
            amp = getattr(noise, name)
            if amp > 0:
                terms[name] = replace(terms[name], noise=UniformNoiseCfg(-amp, amp, operation="add"))
    return ObservationCfg(
        groups={"policy": ObsGroupCfg(terms=terms, members=members, enable_corruption=noise is not None)}
    )


def build_go2_action_cfg(robot_spec: RobotSpec, *, action_clip: float) -> ActionCfg:
    clip = (-action_clip, action_clip)
    terms: dict[str, ActionTermCfg] = {}
    for actuator in robot_spec.actuators:
        terms[actuator.joint] = ActionTermCfg(
            entity=RobotEntityCfg(joint_names=actuator.joint),
            target_mode="position",
            clip=clip,
            scale=actuator.action_scale,
            use_default_offset=True,
        )
    return ActionCfg(terms=terms)


def build_go2_walk_cfg(
    params: Go2TaskConfig,
    robot_spec: RobotSpec,
    *,
    trackers: _Go2StepTrackers,
) -> DirectTaskCfg:
    """Build Go2's flat-ground velocity-tracking DirectTaskCfg."""

    base = RobotEntityCfg(body_names="base")
    rew = params.reward
    actuator = robot_spec.actuators[0]

    terminations = TerminationCfg(
        terms={
            "base_contact": DoneTermCfg(
                func=_base_contact_exceeds,
                params={"threshold_n": params.base_contact_force_threshold},
            ),
            "timeout": DoneTermCfg(
                func=mdp.terminations.time_out_seconds,
                time_out=True,
                params={"max_seconds": params.max_episode_duration_s or 20.0},
            ),
        }
    )

    rewards = RewardCfg(
        reference_dt_s=1.0,
        terms={
            "track_lin_vel_xy_exp": RewTermCfg(
                func=_track_lin_vel_xy_exp,
                weight=rew.track_lin_vel_xy_exp,
                time_mode="rate",
                params={"entity": base, "std": rew.tracking_std},
            ),
            "track_ang_vel_z_exp": RewTermCfg(
                func=_track_ang_vel_z_exp,
                weight=rew.track_ang_vel_z_exp,
                time_mode="rate",
                params={"entity": base, "std": rew.tracking_std},
            ),
            "lin_vel_z_l2": RewTermCfg(
                func=_lin_vel_z_l2,
                weight=rew.lin_vel_z_l2,
                time_mode="rate",
                params={"entity": base},
            ),
            "ang_vel_xy_l2": RewTermCfg(
                func=_ang_vel_xy_l2,
                weight=rew.ang_vel_xy_l2,
                time_mode="rate",
                params={"entity": base},
            ),
            "dof_torques_l2": RewTermCfg(
                func=_dof_torques_l2,
                weight=rew.dof_torques_l2,
                time_mode="rate",
                params={
                    "stiffness": actuator.stiffness,
                    "damping": actuator.damping,
                    "effort_limit": actuator.effort_limit,
                },
            ),
            "dof_acc_l2": RewTermCfg(
                func=_dof_acc_l2,
                weight=rew.dof_acc_l2,
                time_mode="rate",
                params={"trackers": trackers, "default_dt": 0.02},
            ),
            "action_rate_l2": RewTermCfg(
                func=mdp.rewards.action_rate_l2,
                weight=rew.action_rate_l2,
                time_mode="rate",
                params={},
            ),
            "feet_air_time": RewTermCfg(
                func=_feet_air_time_reward,
                weight=rew.feet_air_time,
                time_mode="rate",
                params={
                    "trackers": trackers,
                    "default_dt": 0.02,
                    "force_threshold": params.foot_contact_force_threshold,
                    "air_threshold": params.feet_air_time_threshold_s,
                    "moving_threshold": params.moving_command_threshold,
                },
            ),
            "flat_orientation_l2": RewTermCfg(
                func=_flat_orientation_l2,
                weight=rew.flat_orientation_l2,
                time_mode="rate",
                params={"entity": base},
            ),
        },
    )

    cmd = params.command
    return DirectTaskCfg(
        task=params,
        control_interface=ControlInterface(
            kind="planar_locomotion",
            channels=(
                ControlChannelSpec(
                    name="velocity",
                    width=3,
                    default_values=(0.0, 0.0, 0.0),
                    recommended_min=(
                        min(0.0, cmd.lin_vel_x_min),
                        min(0.0, cmd.lin_vel_y_min),
                        min(0.0, cmd.ang_vel_z_min),
                    ),
                    recommended_max=(
                        max(0.0, cmd.lin_vel_x_max),
                        max(0.0, cmd.lin_vel_y_max),
                        max(0.0, cmd.ang_vel_z_max),
                    ),
                    units=("m/s", "m/s", "rad/s"),
                ),
            ),
            locomotion=LocomotionMapping(channel="velocity", forward_index=0, lateral_index=1, yaw_rate_index=2),
        ),
        actions=build_go2_action_cfg(robot_spec, action_clip=params.action_clip),
        observations=build_go2_observation_cfg(robot_spec, params.observation_noise, rough=params.rough),
        terminations=terminations,
        rewards=rewards,
        curriculum=None,
        terrain_config_path=None,
    )


class Go2Task(ManagerBasedTask):
    """Unitree Go2 locomotion DirectTask with Isaac-Lab-matched commands and metrics."""

    def __init__(
        self,
        resolved_params: Go2TaskConfig,
        *,
        control_dt: float = 0.02,
        batch_size: int = 1,
        device: str = "cpu",
        robot_spec: RobotSpec | None = None,
        observation_shapes: ObservationShapeTable | None = None,
    ) -> None:
        self._control_dt = float(control_dt)
        self.go2_config = resolved_params
        self._trackers = _Go2StepTrackers(batch_size=batch_size, device=device)
        self._velocity_source = Go2VelocityCommandSource(
            config=resolved_params.command,
            batch_size=batch_size,
            device=device,
        )
        super().__init__(
            robot_spec=robot_spec,
            control_dt=control_dt,
            batch_size=batch_size,
            device=device,
            command_source=self._velocity_source,
            cfg_factory=lambda spec: build_go2_walk_cfg(resolved_params, spec, trackers=self._trackers),
            extra_field_widths={SCAN.fields[0].name: SCAN.fields[0].shape[0]} if resolved_params.rough else None,
            task_config=resolved_params,
            observation_shapes=observation_shapes,
        )

    @property
    def command_source(self) -> CommandSource:
        return super().command_source

    @property
    def schema(self) -> SessionSchema:
        schema = super().schema
        if not self.go2_config.rough or self.robot_spec is None:
            return schema
        return SessionSchema((*schema.state_requirements, SCAN.fields[0].to_mapping()), schema.action_schema)

    def compute_terminations(self, context: StepContext) -> TerminationResult:
        result = super().compute_terminations(context)
        if not self.go2_config.rough:
            return result
        complete = (
            torch.linalg.vector_norm(context.transition_state["robot.body.base.body_pose"][:, :2], dim=1) > 4.0
        ) & ~result.terminated
        truncated = result.truncated | complete
        return TerminationResult(
            result.terminated, truncated, {**result.reason, "timeout": truncated, "tile_complete": complete}
        )

    def align_batch(self, batch_size: int) -> None:
        super().align_batch(batch_size)
        self._trackers.resize(batch_size)
        source = self.command_source
        if isinstance(source, Go2VelocityCommandSource) and source.batch_size != batch_size:
            self._velocity_source = Go2VelocityCommandSource(
                config=source.config,
                batch_size=batch_size,
                device=source.device,
                run_seed=source.run_seed,
            )
            self.use_command_source(self._velocity_source)

    def on_reset(self, reset_mask: torch.Tensor, post_reset_state: Mapping[str, torch.Tensor]) -> dict[str, Any]:
        result = super().on_reset(reset_mask, post_reset_state)
        self._trackers.reset_slots(reset_mask, post_reset_state)
        return result

    def compute_rewards(self, context: StepContext, terminations: TerminationResult) -> torch.Tensor:
        rewards = super().compute_rewards(context, terminations)
        # Update air-time & previous joint velocity after reward evaluation for this step.
        dt = float(context.transition_dt if context.transition_dt is not None else self._control_dt)
        forces = _foot_forces(context.transition_state)
        in_contact = forces > self.go2_config.foot_contact_force_threshold
        slots = _slot_index(context, self._trackers.batch_size)
        tracker_device = self._trackers.device
        slot_idx = None if slots is None else slots.to(device=tracker_device)
        raw_air = self._trackers.air_time if slot_idx is None else self._trackers.air_time[slot_idx]
        raw_last = self._trackers.last_air_time if slot_idx is None else self._trackers.last_air_time[slot_idx]
        raw_contact = self._trackers.contact_time if slot_idx is None else self._trackers.contact_time[slot_idx]
        air_time = raw_air.to(device=forces.device, dtype=forces.dtype)
        last_air = raw_last.to(device=forces.device, dtype=forces.dtype)
        contact_time = raw_contact.to(device=forces.device, dtype=forces.dtype)
        first_contact = in_contact & (air_time > 0.0)
        new_last = torch.where(first_contact, air_time + dt, last_air).to(device=tracker_device)
        new_air = torch.where(in_contact, torch.zeros_like(air_time), air_time + dt).to(device=tracker_device)
        new_contact = torch.where(in_contact, contact_time + dt, torch.zeros_like(contact_time)).to(
            device=tracker_device
        )
        new_prev_vel = _concat_joint_field(context.transition_state, "joint_velocity").to(
            device=tracker_device, dtype=torch.float32
        )
        if slot_idx is None:
            self._trackers.last_air_time = new_last
            self._trackers.air_time = new_air
            self._trackers.contact_time = new_contact
            self._trackers.prev_joint_vel = new_prev_vel
        else:
            self._trackers.last_air_time[slot_idx] = new_last
            self._trackers.air_time[slot_idx] = new_air
            self._trackers.contact_time[slot_idx] = new_contact
            self._trackers.prev_joint_vel[slot_idx] = new_prev_vel
        return rewards

    def collect_metrics(
        self,
        context: StepContext,
        terminations: TerminationResult,
    ) -> Mapping[str, torch.Tensor | float]:
        context = self.context_with_command(context)
        metrics: dict[str, torch.Tensor | float] = dict(super().collect_metrics(context, terminations))
        if self.robot_spec is None:
            return metrics
        base = RobotEntityCfg(body_names="base")
        base.resolve(self.robot_spec)
        vel_b = mdp_metrics.body_lin_vel_b(context, entity=base)
        ang_b = mdp_metrics.body_ang_vel_b(context, entity=base)
        cmd = _published_command(context)
        pose = context.transition_state["robot.body.base.body_pose"].reshape(-1, 7)
        base_force = context.transition_state[_BASE_CONTACT_FIELD].reshape(-1)
        foot_contact = (_foot_forces(context.transition_state) > self.go2_config.foot_contact_force_threshold).float()
        metrics.update(
            {
                "go2/forward_velocity": vel_b[:, 0],
                "go2/lateral_velocity": vel_b[:, 1],
                "go2/yaw_rate": ang_b[:, 2],
                "go2/body_height": pose[:, 2],
                "go2/linear_velocity_error": torch.linalg.vector_norm(vel_b[:, :2] - cmd[:, :2], dim=1),
                "go2/yaw_rate_error": (ang_b[:, 2] - cmd[:, 2]).abs(),
                "go2/base_contact_force": base_force,
                "go2/base_contact": (base_force > self.go2_config.base_contact_force_threshold).float(),
                "go2/calf_contact_fraction": foot_contact.mean(dim=1),
            }
        )
        return metrics


@dataclass(frozen=True, slots=True)
class Go2EvaluationResult:
    """Summary of Go2 velocity tracking and survival during rollout evaluation."""

    task_id: str
    checkpoint: Path
    steps: int
    completed_episodes: int
    mean_episode_length: float
    mean_reward: float
    measured_seconds: float
    mean_planar_error_mps: float
    mean_yaw_error_rad_s: float
    mean_body_height_m: float
    base_contact_rate: float


@final
class Go2Evaluator(TaskEvaluator):
    """Aggregate Go2 tracking errors and stability metrics."""

    def __init__(self, sample_hz: float) -> None:
        self._sample_hz = sample_hz
        self._measured_s = 0.0
        self._xy_err_sum = 0.0
        self._yaw_err_sum = 0.0
        self._height_sum = 0.0
        self._base_contact_episodes = 0
        self._completed = 0

    @override
    def observe(
        self,
        observations: Mapping[str, torch.Tensor],
        actions: torch.Tensor,
        metrics: Mapping[str, object],
        rewards: torch.Tensor,
        dones: torch.Tensor,
        terminal_episode_lengths: torch.Tensor,
    ) -> None:
        del observations, actions, rewards, terminal_episode_lengths
        dt = float(cast(float, metrics.get("transition_dt_s", 1.0 / self._sample_hz)))
        self._measured_s += dt

        def metric(key: str) -> torch.Tensor:
            value = metrics[f"go2/{key}"]
            if not isinstance(value, torch.Tensor):
                raise TypeError(f"Go2 metric {key} must be a tensor")
            return value

        xy_err = metric("linear_velocity_error")
        yaw_err = metric("yaw_rate_error")
        height = metric("body_height")
        base_contact = metric("base_contact")
        self._xy_err_sum += float(xy_err.mean().item()) * dt
        self._yaw_err_sum += float(yaw_err.mean().item()) * dt
        self._height_sum += float(height.mean().item()) * dt
        completed = dones.bool()
        if bool(completed.any()):
            self._completed += int(completed.sum().item())
            self._base_contact_episodes += int((base_contact[completed] > 0.5).sum().item())

    @override
    def finish(self, summary: EvaluationSummary) -> Go2EvaluationResult:
        denom = max(self._measured_s, 1e-9)
        episodes = max(self._completed, 1)
        return Go2EvaluationResult(
            task_id=summary.task_id,
            checkpoint=summary.checkpoint,
            steps=summary.steps,
            completed_episodes=summary.completed_episodes,
            mean_episode_length=summary.mean_episode_length,
            mean_reward=summary.mean_reward,
            measured_seconds=self._measured_s,
            mean_planar_error_mps=self._xy_err_sum / denom,
            mean_yaw_error_rad_s=self._yaw_err_sum / denom,
            mean_body_height_m=self._height_sum / denom,
            base_contact_rate=self._base_contact_episodes / episodes if self._completed else 0.0,
        )


def format_go2_evaluation(result: Any) -> str:
    """Format a Go2EvaluationResult for CLI verification output."""

    typed = cast(Go2EvaluationResult, result)
    return (
        f"[VERIFY] task={typed.task_id} checkpoint={typed.checkpoint} steps={typed.steps} "
        f"episodes={typed.completed_episodes} episode_length={typed.mean_episode_length:.3f} "
        f"xy_err_mps={typed.mean_planar_error_mps:.4f} yaw_err_rad_s={typed.mean_yaw_error_rad_s:.4f} "
        f"body_height_m={typed.mean_body_height_m:.4f} base_contact_rate={typed.base_contact_rate:.4f} "
        f"mean_reward={typed.mean_reward:.6f} shutdown=PASS"
    )
