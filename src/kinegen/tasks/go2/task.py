from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass, replace
from pathlib import Path
from typing import Any, cast, final

import torch
from typing_extensions import override

from kinegen.assets.robots.go2 import GO2_FEET, GO2_JOINTS
from kinegen.core.config.entity import RobotEntityCfg
from kinegen.core.config.robot import RobotSpec
from kinegen.core.direct.manager_task import ManagerBasedTask
from kinegen.core.direct.robot_observation import ObservationShapeTable
from kinegen.core.direct.task import DirectTaskCfg
from kinegen.core.direct.types import SessionSchema, StepContext, TerminationResult
from kinegen.core.inputs import ResolvedInput
from kinegen.core.mdp import lib as mdp
from kinegen.core.mdp.lib import metrics as mdp_metrics
from kinegen.core.mdp.lib.commands import UniformVelocityCommand, UniformVelocityCommandCfg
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
_FOOT_CONTACT_FIELDS = tuple(f"robot.body.{name.lower()}.contact_force" for name in GO2_FEET)


def _published_command(ctx: StepContext) -> torch.Tensor:
    value = ctx.transition_state.get("velocity")
    if value is None:
        raise ConfigError(
            "missing published command channel 'velocity'",
            code="CONFIG_MISSING_FIELD",
            path="velocity",
        )
    return value.reshape(value.shape[0], -1)


def _foot_forces(state: Mapping[str, torch.Tensor]) -> torch.Tensor:
    return torch.cat([state[name].reshape(-1, 1) for name in _FOOT_CONTACT_FIELDS], dim=1)


def _velocity_command_cfg(cfg: Go2CommandConfig) -> UniformVelocityCommandCfg:
    return UniformVelocityCommandCfg(
        lin_vel_x=(cfg.lin_vel_x_min, cfg.lin_vel_x_max),
        lin_vel_y=(cfg.lin_vel_y_min, cfg.lin_vel_y_max),
        ang_vel_z=(cfg.ang_vel_z_min, cfg.ang_vel_z_max),
        heading=(cfg.heading_min, cfg.heading_max),
        heading_command=cfg.heading_command,
        heading_control_stiffness=cfg.heading_control_stiffness,
        rel_standing_envs=cfg.standing_probability,
        rel_heading_envs=1.0 if cfg.heading_command else 0.0,
        resampling_time_range=(cfg.resampling_time_s, cfg.resampling_time_s),
        channel_name="velocity",
    )


def build_go2_observation_cfg(
    robot_spec: RobotSpec, noise: Go2ObservationNoiseConfig | None = None, *, rough: bool = False
) -> ObservationCfg:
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


def build_go2_walk_cfg(params: Go2TaskConfig, robot_spec: RobotSpec) -> DirectTaskCfg:
    base = RobotEntityCfg(body_names="base")
    feet = RobotEntityCfg(body_names=GO2_FEET)
    joints = RobotEntityCfg(joint_names=GO2_JOINTS)
    rew = params.reward

    terminations = TerminationCfg(
        terms={
            "base_contact": DoneTermCfg(
                func=mdp.terminations.contact_force_exceeds,
                params={"entity": base, "threshold_n": params.base_contact_force_threshold},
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
                func=mdp.rewards.track_lin_vel_xy,
                weight=rew.track_lin_vel_xy_exp,
                time_mode="rate",
                params={"entity": base, "command_channel": "velocity", "std": rew.tracking_std},
            ),
            "track_ang_vel_z_exp": RewTermCfg(
                func=mdp.rewards.track_ang_vel_z,
                weight=rew.track_ang_vel_z_exp,
                time_mode="rate",
                params={"entity": base, "command_channel": "velocity", "std": rew.tracking_std},
            ),
            "lin_vel_z_l2": RewTermCfg(
                func=mdp.rewards.lin_vel_z_l2,
                weight=rew.lin_vel_z_l2,
                time_mode="rate",
                params={"entity": base},
            ),
            "ang_vel_xy_l2": RewTermCfg(
                func=mdp.rewards.ang_vel_xy_l2,
                weight=rew.ang_vel_xy_l2,
                time_mode="rate",
                params={"entity": base},
            ),
            "dof_torques_l2": RewTermCfg(
                func=mdp.rewards.joint_torque_l2,
                weight=rew.dof_torques_l2,
                time_mode="rate",
                params={"entity": joints},
            ),
            "dof_acc_l2": RewTermCfg(
                func=mdp.rewards.joint_acc_l2,
                weight=rew.dof_acc_l2,
                time_mode="rate",
                params={"entity": joints},
            ),
            "action_rate_l2": RewTermCfg(
                func=mdp.rewards.action_rate_l2,
                weight=rew.action_rate_l2,
                time_mode="rate",
                params={},
            ),
            "feet_air_time": RewTermCfg(
                func=mdp.rewards.FeetAirTime(),
                weight=rew.feet_air_time,
                time_mode="rate",
                params={
                    "entity": feet,
                    "threshold_s": params.feet_air_time_threshold_s,
                    "command_channel": "velocity",
                    "command_threshold": params.moving_command_threshold,
                    "contact_threshold": params.foot_contact_force_threshold,
                },
            ),
            "flat_orientation_l2": RewTermCfg(
                func=mdp.rewards.flat_orientation_l2,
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
    def __init__(
        self,
        resolved_params: Go2TaskConfig,
        *,
        control_dt: float = 0.02,
        batch_size: int = 1,
        device: str = "cpu",
        robot_spec: RobotSpec | None = None,
        observation_shapes: ObservationShapeTable | None = None,
        scan: ResolvedInput = SCAN,
    ) -> None:
        self._terrain_field = scan.fields[0]
        self._control_dt = float(control_dt)
        self.go2_config = resolved_params
        self._velocity_source = UniformVelocityCommand(
            cfg=_velocity_command_cfg(resolved_params.command),
            batch_size=batch_size,
            device=device,
            run_seed=42,
        )
        self._base_entity: RobotEntityCfg | None = None
        super().__init__(
            robot_spec=robot_spec,
            control_dt=control_dt,
            batch_size=batch_size,
            device=device,
            command_source=self._velocity_source,
            cfg_factory=lambda spec: build_go2_walk_cfg(resolved_params, spec),
            extra_field_widths=(
                {self._terrain_field.name: self._terrain_field.shape[0]} if resolved_params.rough else None
            ),
            task_config=resolved_params,
            observation_shapes=observation_shapes,
        )

    @property
    def schema(self) -> SessionSchema:
        schema = super().schema
        if not self.go2_config.rough or self.robot_spec is None:
            return schema
        return SessionSchema((*schema.state_requirements, self._terrain_field.to_mapping()), schema.action_schema)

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
        source = self.command_source
        if isinstance(source, UniformVelocityCommand) and source.batch_size != batch_size:
            self._velocity_source = source.with_batch_size(batch_size)
            self.use_command_source(self._velocity_source)

    def collect_metrics(
        self,
        context: StepContext,
        terminations: TerminationResult,
    ) -> Mapping[str, torch.Tensor | float]:
        context = self.context_with_command(context)
        metrics: dict[str, torch.Tensor | float] = dict(super().collect_metrics(context, terminations))
        if self.robot_spec is None:
            return metrics
        if self._base_entity is None:
            base = RobotEntityCfg(body_names="base")
            base.resolve(self.robot_spec)
            self._base_entity = base
        base = self._base_entity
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
    typed = cast(Go2EvaluationResult, result)
    return (
        f"[VERIFY] task={typed.task_id} checkpoint={typed.checkpoint} steps={typed.steps} "
        f"episodes={typed.completed_episodes} episode_length={typed.mean_episode_length:.3f} "
        f"xy_err_mps={typed.mean_planar_error_mps:.4f} yaw_err_rad_s={typed.mean_yaw_error_rad_s:.4f} "
        f"body_height_m={typed.mean_body_height_m:.4f} base_contact_rate={typed.base_contact_rate:.4f} "
        f"mean_reward={typed.mean_reward:.6f} shutdown=PASS"
    )
