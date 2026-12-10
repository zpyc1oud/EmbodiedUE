"""Declarative observation graph building blocks compiled into ``ObservationPlan``."""

from __future__ import annotations

from collections.abc import Mapping, Sequence

from uerl.core.mdp.terms import ObsNoiseCfg, ObsTermCfg
from uerl.errors import ConfigError


def compose_obs_terms(*fragments: Mapping[str, ObsTermCfg]) -> dict[str, ObsTermCfg]:
    """Merge observation term fragments while rejecting duplicate term names."""

    merged: dict[str, ObsTermCfg] = {}
    for fragment in fragments:
        for name, term in fragment.items():
            if name in merged:
                raise ConfigError(
                    f"duplicate observation term {name!r}",
                    code="CONFIG_OUT_OF_RANGE",
                    path=f"observations.{name}",
                )
            merged[name] = term
    return merged


def body_pose(
    body: str = "base_link",
    *,
    pose_name: str = "pose",
    quat_name: str = "quat",
) -> dict[str, ObsTermCfg]:
    """Select ``body_pose`` and slice its ``(x, y, z, w)`` quaternion."""

    return {
        pose_name: ObsTermCfg(op="select", params={"field": f"robot.body.{body}.body_pose"}),
        quat_name: ObsTermCfg(op="slice", inputs=(pose_name,), params={"start": 3, "width": 4}),
    }


def base_lin_vel_b(
    body: str = "base_link",
    *,
    name: str = "lin_vel_b",
    raw_name: str = "lin_vel_w",
    quat_term: str = "quat",
    noise: ObsNoiseCfg | None = None,
) -> dict[str, ObsTermCfg]:
    """Select world linear velocity and rotate it into the body frame."""

    return {
        raw_name: ObsTermCfg(op="select", params={"field": f"robot.body.{body}.body_linear_velocity"}),
        name: ObsTermCfg(op="rotate_inverse", inputs=(quat_term, raw_name), noise=noise),
    }


def base_ang_vel_b(
    body: str = "base_link",
    *,
    name: str = "ang_vel_b",
    raw_name: str = "ang_vel_w",
    quat_term: str = "quat",
    noise: ObsNoiseCfg | None = None,
) -> dict[str, ObsTermCfg]:
    """Select world angular velocity and rotate it into the body frame."""

    return {
        raw_name: ObsTermCfg(op="select", params={"field": f"robot.body.{body}.body_angular_velocity"}),
        name: ObsTermCfg(op="rotate_inverse", inputs=(quat_term, raw_name), noise=noise),
    }


def projected_gravity_b(
    *,
    name: str = "gravity_b",
    quat_term: str = "quat",
    gravity: tuple[float, float, float] = (0.0, 0.0, -1.0),
    noise: ObsNoiseCfg | None = None,
) -> dict[str, ObsTermCfg]:
    """Project the world gravity vector into the body frame."""

    return {
        name: ObsTermCfg(
            op="projected_gravity",
            inputs=(quat_term,),
            params={"gravity": gravity},
            noise=noise,
        ),
    }


def joint_pos_rel(
    joints: Sequence[str],
    default_positions: Mapping[str, float],
    *,
    name: str = "joint_pos_rel",
    raw_name: str = "joint_pos",
    slot_prefix: str = "jp_",
    noise: ObsNoiseCfg | None = None,
) -> dict[str, ObsTermCfg]:
    """Select per-joint positions, concatenate, and subtract default positions."""

    terms: dict[str, ObsTermCfg] = {}
    slots: list[str] = []
    for joint in joints:
        slot = f"{slot_prefix}{joint}"
        terms[slot] = ObsTermCfg(op="select", params={"field": f"robot.joint.{joint}.joint_position"})
        slots.append(slot)
    terms[raw_name] = ObsTermCfg(op="concat", inputs=tuple(slots))
    terms[name] = ObsTermCfg(
        op="joint_pos_rel",
        inputs=(raw_name,),
        params={"default": tuple(default_positions[joint] for joint in joints)},
        noise=noise,
    )
    return terms


def joint_vel(
    joints: Sequence[str],
    *,
    name: str = "joint_vel",
    slot_prefix: str = "jv_",
    noise: ObsNoiseCfg | None = None,
) -> dict[str, ObsTermCfg]:
    """Select per-joint velocities and concatenate them."""

    terms: dict[str, ObsTermCfg] = {}
    slots: list[str] = []
    for joint in joints:
        slot = f"{slot_prefix}{joint}"
        terms[slot] = ObsTermCfg(op="select", params={"field": f"robot.joint.{joint}.joint_velocity"})
        slots.append(slot)
    terms[name] = ObsTermCfg(op="concat", inputs=tuple(slots), noise=noise)
    return terms


def generated_commands(
    channel: str = "velocity",
    width: int = 3,
    *,
    name: str = "velocity_cmd",
) -> dict[str, ObsTermCfg]:
    """Read a named command channel from ``CommandManager``."""

    return {
        name: ObsTermCfg(op="command", params={"channel": channel, "width": int(width)}),
    }


def last_action(*, width: int, name: str = "prev_action") -> dict[str, ObsTermCfg]:
    """Read the previous step action vector."""

    return {
        name: ObsTermCfg(op="previous_action", params={"width": int(width)}),
    }


def body_contacts(
    bodies: Sequence[str],
    *,
    name: str = "contacts",
    slot_prefix: str = "contact_",
) -> dict[str, ObsTermCfg]:
    """Select per-body binary contact flags and concatenate them."""

    terms: dict[str, ObsTermCfg] = {}
    slots: list[str] = []
    for body in bodies:
        slot = f"{slot_prefix}{body}"
        terms[slot] = ObsTermCfg(op="select", params={"field": f"robot.body.{body}.contact"})
        slots.append(slot)
    terms[name] = ObsTermCfg(op="concat", inputs=tuple(slots))
    return terms


__all__ = [
    "base_ang_vel_b",
    "base_lin_vel_b",
    "body_contacts",
    "body_pose",
    "compose_obs_terms",
    "generated_commands",
    "joint_pos_rel",
    "joint_vel",
    "last_action",
    "projected_gravity_b",
]
