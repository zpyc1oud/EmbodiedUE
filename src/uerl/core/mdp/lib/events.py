"""Event terms: Session-mediated randomization at startup, reset, and intervals."""

from __future__ import annotations

import math
from collections.abc import Mapping
from dataclasses import dataclass, field
from typing import Protocol

import torch

from uerl.core.config.entity import RobotEntityCfg
from uerl.core.config.robot import ResetTargetType, RobotConfig, RobotSpec


class EventSessionBridge(Protocol):
    """Session-facing sink for event effects (no direct UE/state writes)."""

    def write_robot_reset_values(self, values: torch.Tensor, mask: torch.Tensor) -> None:
        """Stage ``robot.reset.values`` for the next Session reset encode."""

    def write_terrain_levels(self, levels: torch.Tensor, mask: torch.Tensor) -> None:
        """Stage per-Slot terrain levels for the next Session reset encode."""

    def write_ground_friction(
        self,
        static_friction: torch.Tensor,
        dynamic_friction: torch.Tensor,
        mask: torch.Tensor,
    ) -> None:
        """Stage per-Slot static and dynamic ground friction."""

    def write_terrain_tier_params(self, roughness_scale: torch.Tensor, mask: torch.Tensor) -> None:
        """Stage per-Slot normalized terrain roughness controls."""

    def write_root_push(self, velocity_mps: torch.Tensor, mask: torch.Tensor) -> None:
        """Stage per-Slot root velocity changes in the Slot-local frame."""


@dataclass(frozen=True, slots=True)
class EventEffect:
    """One immutable, Session-bound event mutation for selected Slots."""

    kind: str
    values: torch.Tensor
    mask: torch.Tensor


@dataclass
class RecordingEventBridge:
    """Test/production buffer that records Session-mediated event mutations."""

    calls: list[tuple[str, torch.Tensor, torch.Tensor]] = field(default_factory=list)
    effects: list[EventEffect] = field(default_factory=list)
    robot_reset_values: torch.Tensor | None = None
    terrain_levels: torch.Tensor | None = None

    def write_robot_reset_values(self, values: torch.Tensor, mask: torch.Tensor) -> None:
        self.calls.append(("write_robot_reset_values", values.detach().clone(), mask.detach().clone()))
        staged = values.detach().clone()
        if self.robot_reset_values is None:
            self.robot_reset_values = staged
        else:
            self.robot_reset_values = self.robot_reset_values.clone()
            self.robot_reset_values[mask] = staged[mask]

    def write_terrain_levels(self, levels: torch.Tensor, mask: torch.Tensor) -> None:
        self.calls.append(("write_terrain_levels", levels.detach().clone(), mask.detach().clone()))
        staged = levels.detach().to(dtype=torch.int64).clone()
        if self.terrain_levels is None:
            self.terrain_levels = staged.to(dtype=torch.uint16)
            return
        merged = self.terrain_levels.to(dtype=torch.int64).clone()
        merged[mask] = staged[mask]
        self.terrain_levels = merged.to(dtype=torch.uint16)

    def write_ground_friction(
        self,
        static_friction: torch.Tensor,
        dynamic_friction: torch.Tensor,
        mask: torch.Tensor,
    ) -> None:
        """Record one full-batch ground-friction effect."""

        values = torch.stack(
            (static_friction.reshape(-1), dynamic_friction.reshape(-1)), dim=-1
        ).detach().clone()
        self._record_effect("ground_friction", "write_ground_friction", values, mask)

    def write_terrain_tier_params(self, roughness_scale: torch.Tensor, mask: torch.Tensor) -> None:
        """Record one full-batch terrain-tier parameter effect."""

        values = roughness_scale.detach().clone().reshape(-1, 1)
        self._record_effect("terrain_tier_params", "write_terrain_tier_params", values, mask)

    def write_root_push(self, velocity_mps: torch.Tensor, mask: torch.Tensor) -> None:
        """Record one full-batch Slot-local root push effect."""

        values = velocity_mps.detach().clone().reshape(-1, 3)
        self._record_effect("root_push", "write_root_push", values, mask)

    def drain_effects(self) -> tuple[EventEffect, ...]:
        """Return and clear effects waiting for the next Session exchange."""

        effects = tuple(self.effects)
        self.effects.clear()
        return effects

    def _record_effect(
        self,
        kind: str,
        call_name: str,
        values: torch.Tensor,
        mask: torch.Tensor,
    ) -> None:
        """Record a typed effect while preserving ticket30 call evidence."""

        effect_values = values.detach().clone()
        effect_mask = mask.detach().clone().to(dtype=torch.bool).reshape(-1)
        self.calls.append((call_name, effect_values.clone(), effect_mask.clone()))
        self.effects.append(EventEffect(kind, effect_values, effect_mask))


def _uniform_range(
    value_range: tuple[float, float],
    *,
    shape: tuple[int, ...],
    selected: torch.Tensor,
    generator: torch.Generator,
) -> torch.Tensor:
    """Sample a finite inclusive-exclusive uniform range into selected rows."""

    low, high = float(value_range[0]), float(value_range[1])
    if not math.isfinite(low) or not math.isfinite(high) or low > high:
        raise ValueError("event ranges must be finite and satisfy low <= high")
    values = torch.zeros(shape, dtype=torch.float32)
    if selected.numel():
        draws = torch.empty((int(selected.numel()), *shape[1:]), dtype=torch.float32)
        if low == high:
            draws.fill_(low)
        else:
            draws.uniform_(low, high, generator=generator)
        values[selected] = draws
    return values


def randomize_ground_friction(
    bridge: EventSessionBridge,
    mask: torch.Tensor,
    *,
    entity: RobotEntityCfg | None = None,
    static_range: tuple[float, float],
    dynamic_range: tuple[float, float],
    generator: torch.Generator,
) -> None:
    """Sample and stage per-Slot static/dynamic ground friction.

    Each range is sampled independently for selected Slots. Values are carried
    to the Session as ``[static_friction, dynamic_friction]`` rows.
    """

    del entity
    selected = torch.nonzero(mask.to(device="cpu", dtype=torch.bool).reshape(-1), as_tuple=False).flatten()
    static = _uniform_range(
        static_range,
        shape=(int(mask.numel()),),
        selected=selected,
        generator=generator,
    )
    dynamic = _uniform_range(
        dynamic_range,
        shape=(int(mask.numel()),),
        selected=selected,
        generator=generator,
    )
    bridge.write_ground_friction(static, dynamic, mask)


def randomize_terrain_tier_params(
    bridge: EventSessionBridge,
    mask: torch.Tensor,
    *,
    roughness_scale_range: tuple[float, float],
    generator: torch.Generator,
) -> None:
    """Sample and stage one normalized roughness scale per selected Slot."""

    selected = torch.nonzero(mask.to(device="cpu", dtype=torch.bool).reshape(-1), as_tuple=False).flatten()
    values = _uniform_range(
        roughness_scale_range,
        shape=(int(mask.numel()),),
        selected=selected,
        generator=generator,
    )
    bridge.write_terrain_tier_params(values, mask)


def push_root(
    bridge: EventSessionBridge,
    mask: torch.Tensor,
    *,
    entity: RobotEntityCfg | None = None,
    velocity_range_mps: tuple[float, float],
    generator: torch.Generator,
) -> None:
    """Sample a 3-D Slot-local root velocity delta per selected Slot.

    The scalar range applies independently to X, Y, and Z. The Worker applies
    the resulting vector as a velocity change, so no mass-dependent impulse
    interpretation is introduced at the event boundary.
    """

    del entity
    selected = torch.nonzero(mask.to(device="cpu", dtype=torch.bool).reshape(-1), as_tuple=False).flatten()
    values = _uniform_range(
        velocity_range_mps,
        shape=(int(mask.numel()), 3),
        selected=selected,
        generator=generator,
    )
    bridge.write_root_push(values, mask)


def sample_robot_reset_distributions(
    *,
    robot_spec: RobotSpec,
    robot_semantics: RobotConfig,
    run_seed: int,
    episode_index: torch.Tensor,
    reset_mask: torch.Tensor,
) -> torch.Tensor | None:
    """Sample Python-owned Robot reset targets into the fixed wire vector.

    Bit-stable with the pre-EventManager ``UERLSessionAdapter._sample_reset_values``
    path: same ``ResetConfig.sample`` seeds and ``resolve_reset_values`` mapping.
    """

    if not robot_spec.reset:
        return None
    selected_ids = torch.nonzero(
        reset_mask.to(device="cpu", dtype=torch.bool).reshape(-1), as_tuple=False
    ).flatten()
    num_slots = int(reset_mask.numel())
    values = torch.zeros((num_slots, len(robot_spec.reset)), dtype=torch.float32)
    for slot_tensor in selected_ids:
        slot_id = int(slot_tensor)
        episode = int(episode_index[slot_id].item()) + 1
        sampled = robot_semantics.reset.sample(
            seed=run_seed,
            episode_index=episode,
            slot_ids=(slot_id,),
        )
        values[slot_id] = torch.tensor(robot_spec.resolve_reset_values(sampled, 0))
    return values


def sample_robot_reset_event(
    bridge: EventSessionBridge,
    mask: torch.Tensor,
    *,
    robot_spec: RobotSpec,
    robot_semantics: RobotConfig,
    run_seed: int,
    episode_index: torch.Tensor,
    generator: torch.Generator | None = None,
) -> None:
    """Reset-mode term: sample distributions and stage them on the Session bridge."""

    del generator
    values = sample_robot_reset_distributions(
        robot_spec=robot_spec,
        robot_semantics=robot_semantics,
        run_seed=run_seed,
        episode_index=episode_index,
        reset_mask=mask,
    )
    if values is not None:
        bridge.write_robot_reset_values(values, mask)


def reset_root_state_uniform(
    bridge: EventSessionBridge,
    mask: torch.Tensor,
    *,
    robot_spec: RobotSpec,
    pose_range: Mapping[str, tuple[float, float]] | None = None,
    velocity_range: Mapping[str, tuple[float, float]] | None = None,
    generator: torch.Generator,
) -> None:
    """Sample uniform root pose/velocity offsets and pack ``robot_spec.reset`` automatically.

    ``pose_range`` accepts keys in ``{"x", "y", "z", "roll", "pitch", "yaw"}``
    (metres / radians relative to the reference ``ROOT_POSE``).
    ``velocity_range`` accepts keys in ``{"x", "y", "z", "roll", "pitch", "yaw"}``
    (m/s and rad/s relative to the reference ``ROOT_VELOCITY``).
    """

    if not robot_spec.reset:
        return
    valid_keys = {"x", "y", "z", "roll", "pitch", "yaw"}
    pose_bounds = dict(pose_range or {})
    vel_bounds = dict(velocity_range or {})
    unknown_pose = set(pose_bounds) - valid_keys
    if unknown_pose:
        raise ValueError(f"unsupported pose_range keys: {sorted(unknown_pose)}")
    unknown_vel = set(vel_bounds) - valid_keys
    if unknown_vel:
        raise ValueError(f"unsupported velocity_range keys: {sorted(unknown_vel)}")

    num_slots = int(mask.numel())
    selected = torch.nonzero(mask.to(device="cpu", dtype=torch.bool).reshape(-1), as_tuple=False).flatten()
    values = _base_reset_buffer(bridge, robot_spec, num_slots)
    if not selected.numel():
        bridge.write_robot_reset_values(values, mask)
        return

    pose_indices: dict[int, int] = {}
    vel_indices: dict[int, int] = {}
    for wire_idx, target in enumerate(robot_spec.reset):
        if target.target_type is ResetTargetType.ROOT_POSE:
            pose_indices[target.component_index] = wire_idx
        elif target.target_type is ResetTargetType.ROOT_VELOCITY:
            vel_indices[target.component_index] = wire_idx

    if pose_indices and pose_bounds:
        pos_keys = ("x", "y", "z")
        for comp, key in enumerate(pos_keys):
            if key in pose_bounds and comp in pose_indices:
                wire_idx = pose_indices[comp]
                offset = _uniform_range(
                    pose_bounds[key], shape=(num_slots,), selected=selected, generator=generator
                )
                ref = float(robot_spec.reset[wire_idx].reference)
                values[selected, wire_idx] = ref + offset[selected]

        if any(k in pose_bounds for k in ("roll", "pitch", "yaw")) and all(
            c in pose_indices for c in (3, 4, 5, 6)
        ):
            roll = (
                _uniform_range(pose_bounds["roll"], shape=(num_slots,), selected=selected, generator=generator)
                if "roll" in pose_bounds
                else torch.zeros(num_slots, dtype=torch.float32)
            )
            pitch = (
                _uniform_range(pose_bounds["pitch"], shape=(num_slots,), selected=selected, generator=generator)
                if "pitch" in pose_bounds
                else torch.zeros(num_slots, dtype=torch.float32)
            )
            yaw = (
                _uniform_range(pose_bounds["yaw"], shape=(num_slots,), selected=selected, generator=generator)
                if "yaw" in pose_bounds
                else torch.zeros(num_slots, dtype=torch.float32)
            )
            ref_q = torch.tensor(
                [float(robot_spec.reset[pose_indices[c]].reference) for c in (3, 4, 5, 6)],
                dtype=torch.float32,
            )
            if float(torch.linalg.vector_norm(ref_q).item()) < 1e-6:
                ref_q = torch.tensor([0.0, 0.0, 0.0, 1.0], dtype=torch.float32)
            delta_q = _quat_from_euler_xyz(roll[selected], pitch[selected], yaw[selected])
            composed = _quat_mul_xyzw(delta_q, ref_q.unsqueeze(0).expand_as(delta_q))
            for idx_offset, comp in enumerate((3, 4, 5, 6)):
                values[selected, pose_indices[comp]] = composed[:, idx_offset]

    if vel_indices and vel_bounds:
        vel_keys = ("x", "y", "z", "roll", "pitch", "yaw")
        for comp, key in enumerate(vel_keys):
            if key in vel_bounds and comp in vel_indices:
                wire_idx = vel_indices[comp]
                offset = _uniform_range(
                    vel_bounds[key], shape=(num_slots,), selected=selected, generator=generator
                )
                ref = float(robot_spec.reset[wire_idx].reference)
                values[selected, wire_idx] = ref + offset[selected]

    bridge.write_robot_reset_values(values, mask)


def reset_joints_by_offset(
    bridge: EventSessionBridge,
    mask: torch.Tensor,
    *,
    robot_spec: RobotSpec,
    position_range: tuple[float, float],
    velocity_range: tuple[float, float] = (0.0, 0.0),
    entity: RobotEntityCfg | None = None,
    generator: torch.Generator,
) -> None:
    """Sample additive uniform joint position/velocity offsets into ``robot_spec.reset``."""

    _reset_joints_wire(
        bridge,
        mask,
        robot_spec=robot_spec,
        position_range=position_range,
        velocity_range=velocity_range,
        entity=entity,
        generator=generator,
        mode="offset",
    )


def reset_joints_by_scale(
    bridge: EventSessionBridge,
    mask: torch.Tensor,
    *,
    robot_spec: RobotSpec,
    position_range: tuple[float, float],
    velocity_range: tuple[float, float] = (1.0, 1.0),
    entity: RobotEntityCfg | None = None,
    generator: torch.Generator,
) -> None:
    """Sample multiplicative uniform joint position/velocity scales into ``robot_spec.reset``."""

    _reset_joints_wire(
        bridge,
        mask,
        robot_spec=robot_spec,
        position_range=position_range,
        velocity_range=velocity_range,
        entity=entity,
        generator=generator,
        mode="scale",
    )


def _reset_joints_wire(
    bridge: EventSessionBridge,
    mask: torch.Tensor,
    *,
    robot_spec: RobotSpec,
    position_range: tuple[float, float],
    velocity_range: tuple[float, float],
    entity: RobotEntityCfg | None,
    generator: torch.Generator,
    mode: str,
) -> None:
    if not robot_spec.reset:
        return
    allowed_joints: set[int] | None = None
    if entity is not None:
        if not entity.resolved:
            entity.resolve(robot_spec)
        allowed_joints = set(entity.joint_ids)

    num_slots = int(mask.numel())
    selected = torch.nonzero(mask.to(device="cpu", dtype=torch.bool).reshape(-1), as_tuple=False).flatten()
    values = _base_reset_buffer(bridge, robot_spec, num_slots)
    if not selected.numel():
        bridge.write_robot_reset_values(values, mask)
        return

    for wire_idx, target in enumerate(robot_spec.reset):
        if target.target_type not in (ResetTargetType.JOINT_POSITION, ResetTargetType.JOINT_VELOCITY):
            continue
        if allowed_joints is not None and target.joint_index not in allowed_joints:
            continue
        value_range = (
            position_range if target.target_type is ResetTargetType.JOINT_POSITION else velocity_range
        )
        draws = _uniform_range(value_range, shape=(num_slots,), selected=selected, generator=generator)
        ref = float(target.reference)
        sampled = ref + draws[selected] if mode == "offset" else ref * draws[selected]
        if target.target_type is ResetTargetType.JOINT_POSITION and target.joint_index is not None:
            joint_top = robot_spec.topology.joints[target.joint_index]
            if joint_top.lower_limit is not None:
                sampled = sampled.clamp(min=float(joint_top.lower_limit))
            if joint_top.upper_limit is not None:
                sampled = sampled.clamp(max=float(joint_top.upper_limit))
        values[selected, wire_idx] = sampled

    bridge.write_robot_reset_values(values, mask)


def _base_reset_buffer(
    bridge: EventSessionBridge,
    robot_spec: RobotSpec,
    num_slots: int,
) -> torch.Tensor:
    width = len(robot_spec.reset)
    existing = getattr(bridge, "robot_reset_values", None)
    if isinstance(existing, torch.Tensor) and existing.shape == (num_slots, width):
        return existing.detach().clone().to(dtype=torch.float32)
    refs = torch.tensor([float(t.reference) for t in robot_spec.reset], dtype=torch.float32)
    return refs.unsqueeze(0).expand(num_slots, width).clone()


def _quat_from_euler_xyz(
    roll: torch.Tensor,
    pitch: torch.Tensor,
    yaw: torch.Tensor,
) -> torch.Tensor:
    cr, sr = (0.5 * roll).cos(), (0.5 * roll).sin()
    cp, sp = (0.5 * pitch).cos(), (0.5 * pitch).sin()
    cy, sy = (0.5 * yaw).cos(), (0.5 * yaw).sin()
    qx = sr * cp * cy - cr * sp * sy
    qy = cr * sp * cy + sr * cp * sy
    qz = cr * cp * sy - sr * sp * cy
    qw = cr * cp * cy + sr * sp * sy
    return torch.stack((qx, qy, qz, qw), dim=1)


def _quat_mul_xyzw(a: torch.Tensor, b: torch.Tensor) -> torch.Tensor:
    ax, ay, az, aw = a.unbind(dim=1)
    bx, by, bz, bw = b.unbind(dim=1)
    qx = aw * bx + ax * bw + ay * bz - az * by
    qy = aw * by - ax * bz + ay * bw + az * bx
    qz = aw * bz + ax * by - ay * bx + az * bw
    qw = aw * bw - ax * bx - ay * by - az * bz
    quat = torch.stack((qx, qy, qz, qw), dim=1)
    norm = torch.linalg.vector_norm(quat, dim=1, keepdim=True).clamp(min=1e-8)
    unit: torch.Tensor = quat / norm
    return unit


def randomize_initial_terrain_levels(
    bridge: EventSessionBridge,
    mask: torch.Tensor,
    *,
    num_levels: int,
    generator: torch.Generator,
) -> None:
    """Startup-mode term: sample terrain levels into ``[0, num_levels)`` per Slot."""

    if num_levels < 1:
        raise ValueError("num_levels must be positive")
    num_slots = int(mask.numel())
    levels = torch.zeros(num_slots, dtype=torch.int64)
    selected = torch.nonzero(mask.to(dtype=torch.bool).reshape(-1), as_tuple=False).flatten()
    if selected.numel():
        draws = torch.randint(
            0,
            num_levels,
            (int(selected.numel()),),
            dtype=torch.int64,
            generator=generator,
        )
        levels[selected] = draws
    bridge.write_terrain_levels(levels.to(dtype=torch.uint16), mask)


__all__ = [
    "EventEffect",
    "EventSessionBridge",
    "RecordingEventBridge",
    "push_root",
    "randomize_ground_friction",
    "randomize_initial_terrain_levels",
    "randomize_terrain_tier_params",
    "reset_joints_by_offset",
    "reset_joints_by_scale",
    "reset_root_state_uniform",
    "sample_robot_reset_distributions",
    "sample_robot_reset_event",
]
