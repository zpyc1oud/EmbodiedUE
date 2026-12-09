"""Build PhantomX ``DirectTaskCfg`` variants via ``replace`` derivation."""

from __future__ import annotations

from dataclasses import replace

from uerl.core.config.entity import RobotEntityCfg
from uerl.core.config.robot import ObsType, RobotSpec
from uerl.core.direct.task import DirectTaskCfg
from uerl.core.mdp import lib as mdp
from uerl.core.mdp.lib.curriculum import TerrainLevelTerm
from uerl.core.mdp.terms import (
    ActionCfg,
    ActionTermCfg,
    CurriculumCfg,
    CurrTermCfg,
    DoneTermCfg,
    GaussianNoiseCfg,
    ObservationCfg,
    ObsGroupCfg,
    ObsTermCfg,
    RewardCfg,
    RewTermCfg,
    TerminationCfg,
)
from uerl.policy.artifact import ControlChannelSpec, ControlInterface, LocomotionMapping
from uerl.tasks.phantomx.config import (
    PHANTOMX_CONTROL_FRAME_DT_SCALE,
    PHANTOMX_DISCRETE_TERRAIN_CONFIG_PATH,
    PHANTOMX_FEET,
    PHANTOMX_JOINTS,
    PHANTOMX_TERRAIN_CONFIG_PATH,
    PhantomXObservationNoiseConfig,
    PhantomXTaskConfig,
)
from uerl.tasks.phantomx.curriculum import PhantomXCommandCurriculum


def build_phantomx_observation_cfg(
    robot_spec: RobotSpec,
    *,
    gait_frequency_hz: float = 2.0,
    observation_noise: PhantomXObservationNoiseConfig | None = None,
) -> ObservationCfg:
    """Declarative observation terms matching ticket 11 / ``build_phantomx_observation_plan``."""

    noise = PhantomXObservationNoiseConfig() if observation_noise is None else observation_noise
    defaults_by_joint = {joint.name: joint.default_position for joint in robot_spec.topology.joints}
    defaults_by_joint.update({actuator.joint: actuator.default_pos for actuator in robot_spec.actuators})
    terms: dict[str, ObsTermCfg] = {
        "pose": ObsTermCfg(
            op="select",
            params={"field": "robot.body.base_link.body_pose"},
        ),
        "lin_vel_w": ObsTermCfg(
            op="select",
            params={"field": "robot.body.base_link.body_linear_velocity"},
        ),
        "ang_vel_w": ObsTermCfg(
            op="select",
            params={"field": "robot.body.base_link.body_angular_velocity"},
        ),
        "quat": ObsTermCfg(op="slice", inputs=("pose",), params={"start": 3, "width": 4}),
        "lin_vel_b": ObsTermCfg(
            op="rotate_inverse",
            inputs=("quat", "lin_vel_w"),
            noise=GaussianNoiseCfg(mean=0.0, std=float(noise.lin_vel_b)),
        ),
        "ang_vel_b": ObsTermCfg(
            op="rotate_inverse",
            inputs=("quat", "ang_vel_w"),
            noise=GaussianNoiseCfg(mean=0.0, std=float(noise.ang_vel_b)),
        ),
        "gravity_b": ObsTermCfg(
            op="projected_gravity",
            inputs=("quat",),
            params={"gravity": (0.0, 0.0, -1.0)},
            noise=GaussianNoiseCfg(mean=0.0, std=float(noise.gravity_b)),
        ),
        "velocity_cmd": ObsTermCfg(
            op="command",
            params={"channel": "velocity", "width": 3},
        ),
        "terrain": ObsTermCfg(
            op="select",
            params={"field": "robot.body.base_link.terrain_height"},
        ),
        "clearance": ObsTermCfg(
            op="select",
            params={"field": "robot.body.base_link.ground_clearance"},
        ),
    }
    contact_slots: list[str] = []
    for foot in PHANTOMX_FEET:
        slot = f"contact_{foot}"
        terms[slot] = ObsTermCfg(
            op="select",
            params={"field": f"robot.body.{foot}.contact"},
        )
        contact_slots.append(slot)
    terms["contacts"] = ObsTermCfg(op="concat", inputs=tuple(contact_slots))

    joint_pos_slots: list[str] = []
    joint_vel_slots: list[str] = []
    for joint in PHANTOMX_JOINTS:
        pos = f"jp_{joint}"
        vel = f"jv_{joint}"
        terms[pos] = ObsTermCfg(
            op="select",
            params={"field": f"robot.joint.{joint}.joint_position"},
        )
        terms[vel] = ObsTermCfg(
            op="select",
            params={"field": f"robot.joint.{joint}.joint_velocity"},
        )
        joint_pos_slots.append(pos)
        joint_vel_slots.append(vel)
    terms["joint_pos"] = ObsTermCfg(op="concat", inputs=tuple(joint_pos_slots))
    terms["joint_pos_rel"] = ObsTermCfg(
        op="joint_pos_rel",
        inputs=("joint_pos",),
        params={"default": tuple(defaults_by_joint[joint] for joint in PHANTOMX_JOINTS)},
        noise=GaussianNoiseCfg(mean=0.0, std=float(noise.joint_pos_rel)),
    )
    terms["joint_vel"] = ObsTermCfg(
        op="concat",
        inputs=tuple(joint_vel_slots),
        noise=GaussianNoiseCfg(mean=0.0, std=float(noise.joint_vel)),
    )
    terms["prev_action"] = ObsTermCfg(
        op="previous_action", params={"width": len(robot_spec.actuators)}
    )
    terms["control_frame_dt"] = ObsTermCfg(
        op="control_frame_dt", params={"scale": PHANTOMX_CONTROL_FRAME_DT_SCALE}
    )
    terms["gait_phase"] = ObsTermCfg(
        op="phase_clock", params={"frequency_hz": float(gait_frequency_hz)}
    )

    policy_members = (
        "lin_vel_b",
        "ang_vel_b",
        "gravity_b",
        "velocity_cmd",
        "terrain",
        "clearance",
        "contacts",
        "joint_pos_rel",
        "joint_vel",
        "prev_action",
        "control_frame_dt",
        "gait_phase",
    )

    critic_terms: dict[str, ObsTermCfg] = {}
    contact_force_slots: list[str] = []
    for index, obs in enumerate(robot_spec.observations):
        if obs.type is not ObsType.CONTACT_FORCE:
            continue
        prefix = "robot.body" if obs.target_kind == "body" else "robot.joint"
        slot = f"critic_contact_force_{index}"
        critic_terms[slot] = ObsTermCfg(
            op="select",
            params={"field": f"{prefix}.{obs.target}.contact_force"},
        )
        contact_force_slots.append(slot)
    critic_members: tuple[str, ...]
    if contact_force_slots:
        if len(contact_force_slots) == 1:
            critic_members = (*policy_members, contact_force_slots[0])
        else:
            critic_terms["critic_contact_forces"] = ObsTermCfg(
                op="concat",
                inputs=tuple(contact_force_slots),
            )
            critic_members = (*policy_members, "critic_contact_forces")
    else:
        critic_members = policy_members

    return ObservationCfg(
        groups={
            "policy": ObsGroupCfg(
                terms=terms,
                members=policy_members,
                enable_corruption=True,
            ),
            "critic": ObsGroupCfg(
                terms=critic_terms,
                members=critic_members,
                enable_corruption=False,
            ),
        }
    )


def build_phantomx_action_cfg(robot_spec: RobotSpec, *, action_clip: float) -> ActionCfg:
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


def build_phantomx_walk_cfg(
    params: PhantomXTaskConfig,
    robot_spec: RobotSpec,
    *,
    control_dt: float,
) -> DirectTaskCfg:
    """Flat-walk composed task (pursuit reuses this MDP; terrain variants ``replace`` it)."""

    del control_dt
    base = RobotEntityCfg(body_names="base_link")
    tripod_a = RobotEntityCfg(body_names=("tibia_rf", "tibia_lm", "tibia_rr"))
    tripod_b = RobotEntityCfg(body_names=("tibia_lf", "tibia_rm", "tibia_lr"))
    joints = RobotEntityCfg(joint_names=tuple(PHANTOMX_JOINTS))

    terminations = TerminationCfg(
        terms={
            "base_contact": DoneTermCfg(
                func=mdp.terminations.contact_force_exceeds,
                params={
                    "entity": base,
                    "threshold_n": params.base_contact_force_threshold,
                },
            ),
            "timeout": DoneTermCfg(
                func=mdp.terminations.time_out_seconds,
                time_out=True,
                params={"max_seconds": params.max_episode_duration_s or 0.0},
            ),
        }
    )

    rewards = RewardCfg(
        reference_dt_s=params.reference_dt_s,
        terms={
            "track_lin_vel_xy": RewTermCfg(
                func=mdp.rewards.track_lin_vel_xy,
                weight=params.track_lin_vel_xy_weight,
                time_mode="rate",
                params={
                    "entity": base,
                    "command_channel": "velocity",
                    "std": params.velocity_tracking_std,
                },
            ),
            "track_ang_vel_z": RewTermCfg(
                func=mdp.rewards.track_ang_vel_z,
                weight=params.track_ang_vel_z_weight,
                time_mode="rate",
                params={
                    "entity": base,
                    "command_channel": "velocity",
                    "std": params.yaw_rate_tracking_std,
                },
            ),
            "lin_vel_z_l2": RewTermCfg(
                func=mdp.rewards.lin_vel_z_l2,
                weight=params.lin_vel_z_l2_weight,
                time_mode="rate",
                params={"entity": base},
            ),
            "ang_vel_xy_l2": RewTermCfg(
                func=mdp.rewards.ang_vel_xy_l2,
                weight=params.ang_vel_xy_l2_weight,
                time_mode="rate",
                params={"entity": base},
            ),
            "flat_orientation_l2": RewTermCfg(
                func=mdp.rewards.flat_orientation_l2,
                weight=params.flat_orientation_l2_weight,
                time_mode="rate",
                params={"entity": base},
            ),
            "action_rate_l2": RewTermCfg(
                func=mdp.rewards.action_rate_l2,
                weight=params.action_rate_l2_weight,
                time_mode="rate",
                params={},
            ),
            "dof_vel_l2": RewTermCfg(
                func=mdp.rewards.joint_vel_l2,
                weight=params.dof_vel_l2_weight,
                time_mode="rate",
                params={"entity": joints},
            ),
            "dof_acc_l2": RewTermCfg(
                func=mdp.rewards.joint_acc_l2,
                weight=params.dof_acc_l2_weight,
                time_mode="rate",
                params={"entity": joints},
            ),
            "gait_phase_contact": RewTermCfg(
                func=mdp.rewards.gait_phase_contact,
                weight=params.gait_phase_contact_weight,
                time_mode="rate",
                params={
                    "group_a": tripod_a,
                    "group_b": tripod_b,
                    "command_channel": "velocity",
                    "frequency_hz": params.gait_frequency_hz,
                    "contact_semantic": "contact_force",
                    "contact_threshold": 0.25,
                },
            ),
        }
    )

    max_lin = max(params.command.initial_speed_max, params.command.post_turn_speed_max)
    max_lat = max(abs(params.command.lateral_speed_min), abs(params.command.lateral_speed_max))
    max_yaw = max(params.max_yaw_rate, abs(params.command.yaw_rate_min), abs(params.command.yaw_rate_max))
    control_interface = ControlInterface(
        kind="planar_locomotion",
        channels=(
            ControlChannelSpec(
                name="velocity",
                width=3,
                default_values=(0.0, 0.0, 0.0),
                recommended_min=(
                    -max_lin if max_lin else 0.0,
                    -max_lat if max_lat else 0.0,
                    -max_yaw if max_yaw else 0.0,
                ),
                recommended_max=(max_lin, max_lat, max_yaw),
                units=("m/s", "m/s", "rad/s"),
            ),
        ),
        locomotion=LocomotionMapping(
            channel="velocity",
            forward_index=0,
            lateral_index=1,
            yaw_rate_index=2,
        ),
    )

    return DirectTaskCfg(
        task=params,
        actions=build_phantomx_action_cfg(robot_spec, action_clip=params.action_clip),
        observations=build_phantomx_observation_cfg(
            robot_spec,
            gait_frequency_hz=params.gait_frequency_hz,
            observation_noise=params.observation_noise,
        ),
        terminations=terminations,
        rewards=rewards,
        curriculum=_phantomx_command_curriculum_cfg(),
        terrain_config_path=None,
        control_interface=control_interface,
    )


def _phantomx_command_curriculum_cfg() -> CurriculumCfg:
    """Declarative command curriculum (runtime params filled by curriculum factory)."""

    return CurriculumCfg(
        terms={
            "command": CurrTermCfg(term_class=PhantomXCommandCurriculum, params={}),
        }
    )


def _phantomx_terrain_curriculum_cfg() -> CurriculumCfg:
    """Command + terrain-level terms (terrain instance still assembled at train time)."""

    return CurriculumCfg(
        terms={
            "command": CurrTermCfg(term_class=PhantomXCommandCurriculum, params={}),
            "terrain": CurrTermCfg(term_class=TerrainLevelTerm, params={}),
        }
    )


def build_phantomx_continuous_terrain_cfg(
    params: PhantomXTaskConfig,
    robot_spec: RobotSpec,
    *,
    control_dt: float,
) -> DirectTaskCfg:
    """Continuous terrain: walk MDP + terrain curriculum + continuous atlas path."""

    return replace(
        build_phantomx_walk_cfg(params, robot_spec, control_dt=control_dt),
        curriculum=_phantomx_terrain_curriculum_cfg(),
        terrain_config_path=PHANTOMX_TERRAIN_CONFIG_PATH,
    )


def build_phantomx_discrete_terrain_cfg(
    params: PhantomXTaskConfig,
    robot_spec: RobotSpec,
    *,
    control_dt: float,
) -> DirectTaskCfg:
    """Discrete terrain: continuous cfg with discrete atlas path."""

    return replace(
        build_phantomx_continuous_terrain_cfg(params, robot_spec, control_dt=control_dt),
        terrain_config_path=PHANTOMX_DISCRETE_TERRAIN_CONFIG_PATH,
    )


__all__ = [
    "build_phantomx_action_cfg",
    "build_phantomx_continuous_terrain_cfg",
    "build_phantomx_discrete_terrain_cfg",
    "build_phantomx_observation_cfg",
    "build_phantomx_walk_cfg",
]
