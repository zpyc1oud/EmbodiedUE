"""PhantomX-specific MDP term functions kept outside the shared operator set."""

from __future__ import annotations

from collections.abc import Mapping

import torch

from uerl.core.config.entity import RobotEntityCfg
from uerl.core.config.robot import RobotSpec
from uerl.core.direct.robot_action import ROBOT_ACTUATOR_TARGET_FIELD
from uerl.core.direct.types import StepContext, TerminationResult
from uerl.core.mdp.lib import metrics as mdp_metrics
from uerl.errors import ConfigError
from uerl.tasks.phantomx.commands import velocity_command_from_latches
from uerl.tasks.phantomx.config import PHANTOMX_COMMAND_FIELDS, PHANTOMX_FEET, PhantomXTaskConfig

# Ticket 28 metric ownership. Keys stay ``phantomx/*`` (AC_003 / evaluator).
# ``lib`` — computed via ``core.mdp.lib.metrics``.
# ``task`` — PhantomX-exclusive command / actuator / reset diagnostics.
PHANTOMX_METRIC_OWNERSHIP: Mapping[str, str] = {
    "phantomx/forward_velocity": "lib",
    "phantomx/lateral_velocity": "lib",
    "phantomx/yaw_rate": "lib",
    "phantomx/body_height": "lib",
    "phantomx/body_clearance": "lib",
    "phantomx/terrain_height_max": "lib",
    "phantomx/terrain_height_min": "lib",
    "phantomx/foot_contact_fraction": "lib",
    "phantomx/base_contact_force": "lib",
    "phantomx/base_contact": "lib",
    "phantomx/upright": "lib",
    "phantomx/displacement": "lib",
    "phantomx/action_clip_fraction": "lib",
    "phantomx/action_rate": "task",
    "phantomx/command_vx": "task",
    "phantomx/command_speed": "task",
    "phantomx/linear_velocity_error": "task",
    "phantomx/yaw_rate_error": "task",
    "phantomx/reset_age_steps": "task",
    "phantomx/reset_event": "task",
    "phantomx/reset_joint_error_max": "task",
    "phantomx/torque_clip_fraction": "task",
    "phantomx/torque_over_limit": "task",
}


def base_contact_force_exceeds(
    ctx: StepContext,
    *,
    entity: RobotEntityCfg,
    threshold_n: float,
) -> torch.Tensor:
    """Fail when scalar base contact force exceeds threshold (legacy PhantomX)."""

    forces = _concat_fields(ctx.transition_state, entity.body_field_names, "contact_force")
    return forces[:, 0] > threshold_n


def collect_phantomx_metrics(
    ctx: StepContext,
    terminations: TerminationResult,
    *,
    config: PhantomXTaskConfig,
    robot_spec: RobotSpec,
) -> Mapping[str, torch.Tensor | float]:
    """Assemble the pre-migration ``phantomx/*`` key set (AC_003).

    Ownership is recorded in ``PHANTOMX_METRIC_OWNERSHIP``: lib helpers
    and task-exclusive diagnostics.
    """

    del terminations
    # Targets, gains, and reset defaults use actuator order, not topology order.
    spec_assets = _resolve_phantomx_spec_assets(robot_spec)
    entity = spec_assets.base_entity
    feet = spec_assets.feet_entity
    joints = spec_assets.joints_entity

    pose = mdp_metrics.body_pose(ctx.transition_state, entity)
    velocity = mdp_metrics.body_lin_vel_b(ctx, entity=entity)
    angular_velocity = mdp_metrics.body_ang_vel_b(ctx, entity=entity)
    command = _velocity_from_state(ctx.transition_state, pose, config)
    body_height = pose[:, 2]
    clearance = mdp_metrics.body_scalar_field(ctx.transition_state, entity, "ground_clearance")
    terrain_max, terrain_min = mdp_metrics.terrain_height_extrema(
        ctx.transition_state, entity
    )
    base_contact_force = mdp_metrics.body_scalar_field(ctx.transition_state, entity, "contact_force")
    base_contact = base_contact_force > config.base_contact_force_threshold
    foot_contact_fraction = mdp_metrics.body_field_mean(
        ctx.transition_state, feet, "contact"
    )
    upright = mdp_metrics.upright_from_pose(pose)
    command_speed = torch.linalg.vector_norm(command[:, :2], dim=1)
    displacement = mdp_metrics.planar_displacement(pose)
    defaults = spec_assets.defaults_tensor(ctx.policy_actions)
    joint_position = _concat_fields(ctx.raw_state, joints.joint_field_names, "joint_position")
    joint_velocity = _concat_fields(ctx.raw_state, joints.joint_field_names, "joint_velocity")
    target = ctx.physical_command[ROBOT_ACTUATOR_TARGET_FIELD]
    stiffness, damping, effort_limit = spec_assets.actuator_tensors(joint_position)
    requested_effort = stiffness * (target - joint_position) - damping * joint_velocity
    torque_clip = requested_effort.abs() > effort_limit
    metrics = {
        "phantomx/forward_velocity": velocity[:, 0],
        "phantomx/lateral_velocity": velocity[:, 1],
        "phantomx/command_vx": command[:, 0],
        "phantomx/command_speed": command_speed,
        "phantomx/linear_velocity_error": torch.linalg.vector_norm(
            velocity[:, :2] - command[:, :2], dim=1
        ),
        "phantomx/yaw_rate": angular_velocity[:, 2],
        "phantomx/yaw_rate_error": (angular_velocity[:, 2] - command[:, 2]).abs(),
        "phantomx/body_height": body_height,
        "phantomx/body_clearance": clearance,
        "phantomx/terrain_height_max": terrain_max,
        "phantomx/terrain_height_min": terrain_min,
        "phantomx/foot_contact_fraction": foot_contact_fraction,
        "phantomx/base_contact_force": base_contact_force,
        "phantomx/base_contact": base_contact.float(),
        "phantomx/upright": upright,
        "phantomx/displacement": displacement,
        "phantomx/reset_age_steps": ctx.episode_steps.to(dtype=torch.float32),
        "phantomx/reset_event": ctx.episode_steps.eq(1).float(),
        "phantomx/reset_joint_error_max": torch.where(
            ctx.episode_steps.eq(1),
            (joint_position - defaults).abs().amax(dim=1),
            torch.zeros_like(displacement),
        ),
        "phantomx/action_clip_fraction": mdp_metrics.action_clip_fraction(
            ctx.policy_actions, clip=config.action_clip
        ),
        "phantomx/torque_clip_fraction": torque_clip.float().mean(dim=1),
        "phantomx/torque_over_limit": torch.relu(requested_effort.abs() - effort_limit).mean(dim=1),
        "phantomx/action_rate": mdp_metrics.action_rate(ctx),
    }
    if set(metrics) != set(PHANTOMX_METRIC_OWNERSHIP):
        raise ConfigError(
            "phantomx metric keys drifted from PHANTOMX_METRIC_OWNERSHIP",
            code="CONFIG_OUT_OF_RANGE",
            path="PHANTOMX_METRIC_OWNERSHIP",
        )
    return metrics


def _velocity_from_state(
    state: Mapping[str, torch.Tensor],
    pose: torch.Tensor,
    config: PhantomXTaskConfig,
) -> torch.Tensor:
    if "velocity" in state:
        return state["velocity"].reshape(pose.shape[0], 3)
    missing = [name for name in PHANTOMX_COMMAND_FIELDS if name not in state]
    if missing:
        raise ConfigError(
            f"missing PhantomX command fields {missing!r}",
            code="CONFIG_MISSING_FIELD",
            path="transition_state",
        )
    return velocity_command_from_latches(
        pose=pose,
        initial_linear=state[PHANTOMX_COMMAND_FIELDS[0]].reshape(pose.shape[0], 2),
        heading=state[PHANTOMX_COMMAND_FIELDS[1]].reshape(pose.shape[0], 1),
        post_turn_linear=state[PHANTOMX_COMMAND_FIELDS[2]].reshape(pose.shape[0], 2),
        config=config,
    )


class _PhantomXSpecAssets:
    """Resolved entities and actuator parameter tables cached per live RobotSpec."""

    __slots__ = (
        "robot_spec",
        "base_entity",
        "feet_entity",
        "joints_entity",
        "_default_values",
        "_stiffness_values",
        "_damping_values",
        "_effort_values",
        "_defaults_cache",
        "_actuator_cache",
    )

    def __init__(self, robot_spec: RobotSpec) -> None:
        self.robot_spec = robot_spec
        entity = RobotEntityCfg(body_names="base_link")
        entity.resolve(robot_spec)
        feet = RobotEntityCfg(body_names=tuple(PHANTOMX_FEET))
        feet.resolve(robot_spec)
        joints = RobotEntityCfg(
            joint_names=tuple(actuator.joint for actuator in robot_spec.actuators),
            preserve_order=True,
        )
        joints.resolve(robot_spec)
        self.base_entity = entity
        self.feet_entity = feet
        self.joints_entity = joints
        self._default_values = [actuator.default_pos for actuator in robot_spec.actuators]
        self._stiffness_values = [actuator.stiffness for actuator in robot_spec.actuators]
        self._damping_values = [actuator.damping for actuator in robot_spec.actuators]
        self._effort_values = [actuator.effort_limit for actuator in robot_spec.actuators]
        self._defaults_cache: dict[tuple[torch.device, torch.dtype], torch.Tensor] = {}
        self._actuator_cache: dict[
            tuple[torch.device, torch.dtype],
            tuple[torch.Tensor, torch.Tensor, torch.Tensor],
        ] = {}

    def defaults_tensor(self, reference: torch.Tensor) -> torch.Tensor:
        key = (reference.device, reference.dtype)
        cached = self._defaults_cache.get(key)
        if cached is not None:
            return cached
        if len(self._defaults_cache) >= 8:
            self._defaults_cache.clear()
        tensor = reference.new_tensor(self._default_values)
        self._defaults_cache[key] = tensor
        return tensor

    def actuator_tensors(
        self, reference: torch.Tensor
    ) -> tuple[torch.Tensor, torch.Tensor, torch.Tensor]:
        key = (reference.device, reference.dtype)
        cached = self._actuator_cache.get(key)
        if cached is not None:
            return cached
        if len(self._actuator_cache) >= 8:
            self._actuator_cache.clear()
        triplet = (
            reference.new_tensor(self._stiffness_values),
            reference.new_tensor(self._damping_values),
            reference.new_tensor(self._effort_values),
        )
        self._actuator_cache[key] = triplet
        return triplet


_SPEC_ASSETS_CACHE: list[_PhantomXSpecAssets] = []


def _resolve_phantomx_spec_assets(robot_spec: RobotSpec) -> _PhantomXSpecAssets:
    for entry in _SPEC_ASSETS_CACHE:
        if entry.robot_spec is robot_spec:
            return entry
    entry = _PhantomXSpecAssets(robot_spec)
    if len(_SPEC_ASSETS_CACHE) >= 8:
        _SPEC_ASSETS_CACHE.pop(0)
    _SPEC_ASSETS_CACHE.append(entry)
    return entry


def _concat_fields(
    state: Mapping[str, torch.Tensor],
    prefixes: tuple[str, ...],
    semantic: str,
) -> torch.Tensor:
    if not prefixes:
        raise ConfigError(
            f"entity resolved no targets for semantic {semantic!r}",
            code="CONFIG_OUT_OF_RANGE",
            path="entity",
        )
    if len(prefixes) == 1:
        name = f"{prefixes[0]}.{semantic}"
        value = state.get(name)
        if value is None:
            raise ConfigError(
                f"missing state field {name!r}",
                code="CONFIG_MISSING_FIELD",
                path=name,
            )
        return value.reshape(value.shape[0], -1)
    tensors = []
    for prefix in prefixes:
        name = f"{prefix}.{semantic}"
        value = state.get(name)
        if value is None:
            raise ConfigError(
                f"missing state field {name!r}",
                code="CONFIG_MISSING_FIELD",
                path=name,
            )
        tensors.append(value.reshape(value.shape[0], -1))
    return torch.cat(tensors, dim=1)


__all__ = [
    "PHANTOMX_METRIC_OWNERSHIP",
    "base_contact_force_exceeds",
    "collect_phantomx_metrics",
]
