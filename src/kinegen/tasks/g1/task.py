from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass
from pathlib import Path
from typing import Any, cast, final

import torch
from typing_extensions import override

from kinegen.core.config.entity import RobotEntityCfg
from kinegen.core.config.robot import RobotSpec
from kinegen.core.direct.robot_observation import ObservationShapeTable
from kinegen.core.direct.types import StepContext, TerminationResult
from kinegen.core.mdp.lib import _cache
from kinegen.core.mdp.lib import metrics as mdp_metrics
from kinegen.errors import ConfigError
from kinegen.tasks.evaluation import EvaluationSummary, TaskEvaluator
from kinegen.tasks.g1.config import SCAN, G1TaskConfig
from kinegen.tasks.g1.env_cfg import build_g1_walk_cfg
from kinegen.tasks.locomotion import (
    UniformVelocityCommandSource,
    VelocityLocomotionTask,
    tile_complete_mask,
)

_TORSO_CONTACT_FIELD = "robot.body.torso_link.contact_force"
_FOOT_CONTACT_FIELDS = (
    "robot.body.left_ankle_roll_link.contact_force",
    "robot.body.right_ankle_roll_link.contact_force",
)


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


class G1Task(VelocityLocomotionTask):
    def __init__(
        self,
        resolved_params: G1TaskConfig,
        *,
        control_dt: float = 0.02,
        batch_size: int = 1,
        device: str = "cpu",
        robot_spec: RobotSpec | None = None,
        observation_shapes: ObservationShapeTable | None = None,
    ) -> None:
        self._control_dt = float(control_dt)
        self.g1_config = resolved_params
        self._pelvis_entity: RobotEntityCfg | None = None
        command_source = UniformVelocityCommandSource(
            config=resolved_params.command,
            batch_size=batch_size,
            pose_field="robot.body.pelvis.body_pose",
            device=device,
        )
        super().__init__(
            robot_spec=robot_spec,
            control_dt=control_dt,
            batch_size=batch_size,
            device=device,
            command_source=command_source,
            cfg_factory=lambda spec: build_g1_walk_cfg(resolved_params, spec),
            task_config=resolved_params,
            observation_shapes=observation_shapes,
            height_field=SCAN.fields[0] if resolved_params.rough else None,
        )

    def compute_terminations(self, context: StepContext) -> TerminationResult:
        result = super().compute_terminations(context)
        if not self.g1_config.rough:
            return result
        complete = (
            tile_complete_mask(
                context.transition_state["robot.body.pelvis.body_pose"][:, :2],
                edge_margin_m=0.0,
            )
            & ~result.terminated
        )
        truncated = result.truncated | complete
        return TerminationResult(
            result.terminated, truncated, {**result.reason, "timeout": truncated, "tile_complete": complete}
        )

    def collect_metrics(
        self,
        context: StepContext,
        terminations: TerminationResult,
    ) -> Mapping[str, torch.Tensor | float]:
        context = self.context_with_command(context)
        metrics: dict[str, torch.Tensor | float] = dict(super().collect_metrics(context, terminations))
        if self.robot_spec is None:
            return metrics
        if self._pelvis_entity is None:
            pelvis = RobotEntityCfg(body_names="pelvis")
            pelvis.resolve(self.robot_spec)
            self._pelvis_entity = pelvis
        pelvis = self._pelvis_entity
        vel_yaw = _cache.body_lin_vel_yaw(context, pelvis)
        ang_w = mdp_metrics.body_ang_vel_b(context, entity=pelvis)
        ang_world = _cache.body_ang_vel_w(context, pelvis)
        cmd = _published_command(context)
        pose = context.transition_state["robot.body.pelvis.body_pose"].reshape(-1, 7)
        torso_force = context.transition_state[_TORSO_CONTACT_FIELD].reshape(-1)
        foot_contact = (_foot_forces(context.transition_state) > self.g1_config.foot_contact_force_threshold).float()
        metrics.update(
            {
                "g1/forward_velocity": vel_yaw[:, 0],
                "g1/lateral_velocity": vel_yaw[:, 1],
                "g1/yaw_rate": ang_world[:, 2],
                "g1/body_ang_vel_xy_norm": torch.linalg.vector_norm(ang_w[:, :2], dim=1),
                "g1/pelvis_height": pose[:, 2],
                "g1/linear_velocity_error": torch.linalg.vector_norm(vel_yaw[:, :2] - cmd[:, :2], dim=1),
                "g1/yaw_rate_error": (ang_world[:, 2] - cmd[:, 2]).abs(),
                "g1/torso_contact_force": torso_force,
                "g1/torso_contact": (torso_force > self.g1_config.torso_contact_force_threshold).float(),
                "g1/foot_contact_fraction": foot_contact.mean(dim=1),
            }
        )
        return metrics


@dataclass(frozen=True, slots=True)
class G1EvaluationResult:
    task_id: str
    checkpoint: Path
    steps: int
    completed_episodes: int
    mean_episode_length: float
    mean_reward: float
    measured_seconds: float
    mean_planar_error_mps: float
    mean_yaw_error_rad_s: float
    mean_pelvis_height_m: float
    torso_contact_rate: float


@final
class G1Evaluator(TaskEvaluator):
    def __init__(self, sample_hz: float) -> None:
        self._sample_hz = sample_hz
        self._measured_s = 0.0
        self._xy_err_sum = 0.0
        self._yaw_err_sum = 0.0
        self._height_sum = 0.0
        self._torso_contact_episodes = 0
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
            value = metrics[f"g1/{key}"]
            if not isinstance(value, torch.Tensor):
                raise TypeError(f"G1 metric {key} must be a tensor")
            return value

        xy_err = metric("linear_velocity_error")
        yaw_err = metric("yaw_rate_error")
        height = metric("pelvis_height")
        torso_contact = metric("torso_contact")
        self._xy_err_sum += float(xy_err.mean().item()) * dt
        self._yaw_err_sum += float(yaw_err.mean().item()) * dt
        self._height_sum += float(height.mean().item()) * dt
        completed = dones.bool()
        if bool(completed.any()):
            self._completed += int(completed.sum().item())
            self._torso_contact_episodes += int((torso_contact[completed] > 0.5).sum().item())

    @override
    def finish(self, summary: EvaluationSummary) -> G1EvaluationResult:
        denom = max(self._measured_s, 1e-9)
        episodes = max(self._completed, 1)
        return G1EvaluationResult(
            task_id=summary.task_id,
            checkpoint=summary.checkpoint,
            steps=summary.steps,
            completed_episodes=summary.completed_episodes,
            mean_episode_length=summary.mean_episode_length,
            mean_reward=summary.mean_reward,
            measured_seconds=self._measured_s,
            mean_planar_error_mps=self._xy_err_sum / denom,
            mean_yaw_error_rad_s=self._yaw_err_sum / denom,
            mean_pelvis_height_m=self._height_sum / denom,
            torso_contact_rate=self._torso_contact_episodes / episodes if self._completed else 0.0,
        )


def format_g1_evaluation(result: Any) -> str:
    typed = cast(G1EvaluationResult, result)
    return (
        f"[VERIFY] task={typed.task_id} checkpoint={typed.checkpoint} steps={typed.steps} "
        f"episodes={typed.completed_episodes} episode_length={typed.mean_episode_length:.3f} "
        f"xy_err_mps={typed.mean_planar_error_mps:.4f} yaw_err_rad_s={typed.mean_yaw_error_rad_s:.4f} "
        f"pelvis_height_m={typed.mean_pelvis_height_m:.4f} torso_contact_rate={typed.torso_contact_rate:.4f} "
        f"mean_reward={typed.mean_reward:.6f} shutdown=PASS"
    )


__all__ = [
    "G1EvaluationResult",
    "G1Evaluator",
    "G1Task",
    "format_g1_evaluation",
]
