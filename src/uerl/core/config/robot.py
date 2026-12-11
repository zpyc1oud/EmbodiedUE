"""Parse YAML RobotConfig declarations into immutable Python semantics.

The RobotConfig declares the semantics that UE reflection cannot read: which
joints are actuators and how they are driven, which observations to collect,
and how reset randomizes the robot state. Built-in robots declare this YAML in
their Python asset modules under ``src/uerl/assets/robots/`` (external or
standalone packages may also load optional asset-adjacent ``robot.yaml``
files). Topology comes from UE reflection and is merged in a later step.
"""

from __future__ import annotations

import math
from collections.abc import Mapping
from dataclasses import dataclass

from ...errors import ConfigError
from .robot_config import (
    ROBOT_CONFIG_FILENAME as ROBOT_CONFIG_FILENAME,
)
from .robot_config import (
    ActuatorConfig as ActuatorConfig,
)
from .robot_config import (
    ObservationConfig as ObservationConfig,
)
from .robot_config import (
    ObsType as ObsType,
)
from .robot_config import (
    ResetConfig as ResetConfig,
)
from .robot_config import (
    ResetTarget as ResetTarget,
)
from .robot_config import (
    ResetTargetType as ResetTargetType,
)
from .robot_config import (
    RobotConfig as RobotConfig,
)
from .robot_config import (
    load_robot_config as load_robot_config,
)
from .robot_config import (
    parse_robot_config as parse_robot_config,
)

_COORDINATE_METADATA: dict[str, tuple[str, str]] = {
    "linear_x": ("prismatic", "m"),
    "linear_y": ("prismatic", "m"),
    "linear_z": ("prismatic", "m"),
    "swing1": ("revolute", "rad"),
    "swing2": ("revolute", "rad"),
    "twist": ("revolute", "rad"),
}
_JOINT_KEYS: frozenset[str] = frozenset(
    {
        "name",
        "parent_body_index",
        "child_body_index",
        "degrees_of_freedom",
        "coordinate",
        "coordinate_type",
        "unit",
        "default_position",
        "lower_limit",
        "upper_limit",
        "child_frame",
        "parent_frame",
    }
)
_BODY_OBS_UNITS: dict[ObsType, str] = {
    ObsType.BODY_POSE: "m,quat_xyzw",
    ObsType.BODY_LINEAR_VELOCITY: "m/s",
    ObsType.BODY_ANGULAR_VELOCITY: "rad/s",
    ObsType.GROUND_CLEARANCE: "m",
    ObsType.CONTACT: "fraction",
    ObsType.CONTACT_FORCE: "N",
    ObsType.TERRAIN_HEIGHT: "m",
}


@dataclass(frozen=True, slots=True)
class ConstraintFrame:
    """Hold one constraint frame in SI position and XYZW quaternion form."""

    position_metres: tuple[float, float, float]
    rotation_xyzw: tuple[float, float, float, float]


@dataclass(frozen=True, slots=True)
class JointTopology:
    """Hold one single-DOF joint reported by UE at initialization."""

    name: str
    parent_body_index: int
    child_body_index: int
    degrees_of_freedom: int
    coordinate: str
    coordinate_type: str
    unit: str
    lower_limit: float | None
    upper_limit: float | None
    child_frame: ConstraintFrame
    parent_frame: ConstraintFrame
    default_position: float


def _as_finite_float(value: object, error_message: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(error_message)
    result = float(value)
    if not math.isfinite(result):
        raise ValueError(error_message)
    return result


def _constraint_frame_from_payload(payload: Mapping[str, object]) -> ConstraintFrame:
    """Convert a validated UE constraint frame payload to its typed form."""
    try:
        if set(payload) != {"position_metres", "rotation_xyzw"}:
            raise ValueError("constraint frame keys are invalid")
        position_value = payload["position_metres"]
        rotation_value = payload["rotation_xyzw"]
        if not isinstance(position_value, list) or not isinstance(rotation_value, list):
            raise ValueError("constraint frame values must be arrays")
        if len(position_value) != 3 or len(rotation_value) != 4:
            raise ValueError("constraint frame arrays must have lengths 3 and 4")
        position_values = tuple(
            _as_finite_float(value, "constraint frame values must be finite numbers") for value in position_value
        )
        rotation_values = tuple(
            _as_finite_float(value, "constraint frame values must be finite numbers") for value in rotation_value
        )
        rotation_length = math.sqrt(sum(value * value for value in rotation_values))
        if not math.isclose(rotation_length, 1.0, rel_tol=1e-6, abs_tol=1e-6):
            raise ValueError("constraint frame quaternion must be normalized")
        return ConstraintFrame(
            position_metres=(position_values[0], position_values[1], position_values[2]),
            rotation_xyzw=(rotation_values[0], rotation_values[1], rotation_values[2], rotation_values[3]),
        )
    except (KeyError, TypeError, ValueError) as exc:
        raise ValueError("invalid constraint frame payload") from exc


def _validate_topology_bodies(
    payload: Mapping[str, object],
) -> tuple[tuple[str, ...], tuple[str, ...], int, bool, list[object]]:
    body_names_value = payload.get("body_names")
    body_motion_types_value = payload.get("body_motion_types")
    joints_value = payload.get("joints")
    root_body_index = payload.get("root_body_index")
    fixed_base = payload.get("fixed_base")
    if (
        not isinstance(body_names_value, list)
        or not isinstance(body_motion_types_value, list)
        or not isinstance(joints_value, list)
        or type(root_body_index) is not int
        or type(fixed_base) is not bool
    ):
        raise ValueError("invalid topology response types")
    if not body_names_value or not all(isinstance(name, str) and name for name in body_names_value):
        raise ValueError("topology body names must be non-empty strings")
    body_names = tuple(str(name) for name in body_names_value)
    if len(set(body_names)) != len(body_names):
        raise ValueError("topology body names must be unique")
    if len(body_motion_types_value) != len(body_names) or not all(
        isinstance(motion_type, str) and motion_type in {"simulated", "kinematic"}
        for motion_type in body_motion_types_value
    ):
        raise ValueError("topology body motion types are invalid")
    body_motion_types = tuple(str(motion_type) for motion_type in body_motion_types_value)
    if not 0 <= root_body_index < len(body_names):
        raise ValueError("topology root body index is out of range")
    kinematic_indices = [index for index, motion_type in enumerate(body_motion_types) if motion_type == "kinematic"]
    if len(kinematic_indices) > 1 or (kinematic_indices and kinematic_indices != [root_body_index]):
        raise ValueError("topology kinematic bodies must contain only the root")
    if fixed_base != (body_motion_types[root_body_index] == "kinematic"):
        raise ValueError("topology fixed_base does not match the root motion type")
    if len(joints_value) != len(body_names) - 1:
        raise ValueError("topology must contain one joint per non-root body")
    return body_names, body_motion_types, root_body_index, fixed_base, joints_value


def _parse_joint_limits(lower: object, upper: object) -> tuple[float | None, float | None]:
    if (lower is None) != (upper is None):
        raise ValueError("topology joint limits must be both null or both numeric")
    if lower is None:
        return None, None
    lower_value = _as_finite_float(lower, "topology joint limits are invalid")
    upper_value = _as_finite_float(upper, "topology joint limits are invalid")
    if lower_value > upper_value:
        raise ValueError("topology joint limits are invalid")
    return lower_value, upper_value


def _parse_topology_joint(
    item: object,
    body_count: int,
    seen_joint_names: set[str],
    parent_by_child: dict[int, int],
) -> JointTopology:
    if not isinstance(item, Mapping) or set(item) != _JOINT_KEYS:
        raise ValueError("topology joint keys are invalid")
    name = item["name"]
    if not isinstance(name, str) or not name or name in seen_joint_names:
        raise ValueError("topology joint names must be unique non-empty strings")
    seen_joint_names.add(name)
    parent = item["parent_body_index"]
    child = item["child_body_index"]
    if type(parent) is not int or type(child) is not int or not (0 <= parent < body_count and 0 <= child < body_count):
        raise ValueError("topology joint body indices are invalid")
    if parent == child or child in parent_by_child:
        raise ValueError("topology joint parent/child wiring is invalid")
    parent_by_child[child] = parent
    degrees_of_freedom = item["degrees_of_freedom"]
    if type(degrees_of_freedom) is not int or degrees_of_freedom != 1:
        raise ValueError("topology joints must have exactly one degree of freedom")
    coordinate = item["coordinate"]
    coordinate_type = item["coordinate_type"]
    unit = item["unit"]
    if not isinstance(coordinate, str) or coordinate not in _COORDINATE_METADATA:
        raise ValueError("topology joint coordinate is invalid")
    expected_type, expected_unit = _COORDINATE_METADATA[coordinate]
    if coordinate_type != expected_type or unit != expected_unit:
        raise ValueError("topology joint coordinate metadata is inconsistent")
    default_position_value = _as_finite_float(item["default_position"], "topology joint default position is invalid")
    lower_value, upper_value = _parse_joint_limits(item["lower_limit"], item["upper_limit"])
    child_frame = _constraint_frame_from_payload(
        item["child_frame"] if isinstance(item["child_frame"], Mapping) else {}
    )
    parent_frame = _constraint_frame_from_payload(
        item["parent_frame"] if isinstance(item["parent_frame"], Mapping) else {}
    )
    return JointTopology(
        name=name,
        parent_body_index=parent,
        child_body_index=child,
        degrees_of_freedom=degrees_of_freedom,
        coordinate=coordinate,
        coordinate_type=coordinate_type,
        unit=unit,
        lower_limit=lower_value,
        upper_limit=upper_value,
        child_frame=child_frame,
        parent_frame=parent_frame,
        default_position=default_position_value,
    )


def _validate_topology_tree(body_count: int, root_body_index: int, parent_by_child: Mapping[int, int]) -> None:
    root_candidates = [index for index in range(body_count) if index not in parent_by_child]
    if root_candidates != [root_body_index]:
        raise ValueError("topology must have exactly one reachable root")
    reachable = {root_body_index}
    changed = True
    while changed:
        changed = False
        for child, parent in parent_by_child.items():
            if parent in reachable and child not in reachable:
                reachable.add(child)
                changed = True
    if len(reachable) != body_count:
        raise ValueError("topology bodies must form one connected tree")


@dataclass(frozen=True, slots=True)
class RobotTopology:
    """Hold the reflected asset topology reported by UE."""

    body_names: tuple[str, ...]
    body_motion_types: tuple[str, ...]
    root_body_index: int
    fixed_base: bool
    joints: tuple[JointTopology, ...]

    @classmethod
    def from_response(cls, payload: Mapping[str, object]) -> RobotTopology:
        """Build and validate a topology from the initialize response."""
        body_names, body_motion_types, root_body_index, fixed_base, joints_value = _validate_topology_bodies(payload)
        seen_joint_names: set[str] = set()
        parent_by_child: dict[int, int] = {}
        joints = tuple(
            _parse_topology_joint(item, len(body_names), seen_joint_names, parent_by_child) for item in joints_value
        )
        _validate_topology_tree(len(body_names), root_body_index, parent_by_child)
        return cls(body_names, body_motion_types, root_body_index, fixed_base, joints)


@dataclass(frozen=True, slots=True)
class ActuatorSpec:
    """Bind one declared actuator to one scalar topology joint."""

    joint: str
    joint_index: int
    body_index: int
    coordinate_type: str
    coordinate: str
    target_mode: str
    target_unit: str
    stiffness: float
    damping: float
    effort_limit: float
    default_pos: float
    action_scale: float
    index: int


@dataclass(frozen=True, slots=True)
class ObservationSpec:
    """Bind one declared observation to an explicit joint or body index."""

    type: ObsType
    target: str
    target_kind: str
    body_index: int | None
    joint_index: int | None
    unit: str
    index: int


@dataclass(frozen=True, slots=True)
class BoundResetTarget:
    """Bind one explicit reset target to topology indices and SI unit."""

    target_type: ResetTargetType
    joint: str | None
    joint_index: int | None
    body_index: int | None
    unit: str
    reference: float
    lower: float
    upper: float
    stream_id: str
    index: int
    component_index: int = 0
    component_count: int = 1

    @property
    def sample_key(self) -> str:
        """Return the source distribution key used by Python reset sampling."""

        return f"{self.target_type.value}:{self.joint}" if self.joint else self.target_type.value

    @property
    def wire_key(self) -> str:
        if self.component_count == 1:
            return self.sample_key
        return f"{self.sample_key}:{self.component_index}"


@dataclass(frozen=True, slots=True)
class RobotSpec:
    """Hold merged semantics and reflected topology indices."""

    actuators: tuple[ActuatorSpec, ...]
    observations: tuple[ObservationSpec, ...]
    reset: tuple[BoundResetTarget, ...]
    body_names: tuple[str, ...]
    topology: RobotTopology

    def resolve_reset_values(
        self,
        sampled: Mapping[str, tuple[float | tuple[float, ...], ...]],
        slot_index: int,
    ) -> tuple[float, ...]:
        """Resolve one Slot's sampled offsets into the indexed absolute reset vector."""

        values: list[float] = []
        for target in self.reset:
            sampled_value = sampled[target.sample_key][slot_index]
            component = sampled_value[target.component_index] if isinstance(sampled_value, tuple) else sampled_value
            values.append(target.reference + component)
        return tuple(values)


def _index_topology(topology: RobotTopology) -> tuple[dict[str, tuple[int, JointTopology]], dict[str, int]]:
    joint_by_name: dict[str, tuple[int, JointTopology]] = {}
    for joint_index, joint in enumerate(topology.joints):
        if joint.name in joint_by_name:
            raise ConfigError(
                f"topology declares joint '{joint.name}' more than once",
                code="AMBIGUOUS_TOPOLOGY_JOINT",
                path=f"topology.joints.{joint.name}",
            )
        joint_by_name[joint.name] = (joint_index, joint)
    body_index_by_name: dict[str, int] = {}
    for body_index, body_name in enumerate(topology.body_names):
        if body_name in body_index_by_name:
            raise ConfigError(
                f"topology declares body '{body_name}' more than once",
                code="AMBIGUOUS_TOPOLOGY_BODY",
                path=f"topology.body_names[{body_index}]",
            )
        body_index_by_name[body_name] = body_index
    return joint_by_name, body_index_by_name


def _bind_actuators(
    config_actuators: tuple[ActuatorConfig, ...],
    joint_by_name: Mapping[str, tuple[int, JointTopology]],
) -> list[ActuatorSpec]:
    actuators: list[ActuatorSpec] = []
    for index, actuator in enumerate(config_actuators):
        joint_index, joint = _resolve_joint(actuator.joint, joint_by_name, f"actuators[{index}].joint")
        if joint.degrees_of_freedom != 1:
            raise ConfigError(
                "scalar actuator config requires a one-degree-of-freedom joint",
                code="ACTUATOR_DIMENSION_MISMATCH",
                path=f"actuators[{index}].joint",
            )
        if actuator.stiffness == 0.0 and actuator.damping == 0.0:
            raise ConfigError(
                "zero-gain actuator is invalid; omit passive joints",
                code="ZERO_GAIN_ACTUATOR",
                path=f"actuators[{index}]",
            )
        target_mode = "position" if actuator.stiffness > 0.0 else "effort"
        target_unit = (
            joint.unit if target_mode == "position" else ("N" if joint.coordinate_type == "prismatic" else "N*m")
        )
        actuators.append(
            ActuatorSpec(
                joint=actuator.joint,
                joint_index=joint_index,
                body_index=joint.child_body_index,
                coordinate_type=joint.coordinate_type,
                coordinate=joint.coordinate,
                target_mode=target_mode,
                target_unit=target_unit,
                stiffness=actuator.stiffness,
                damping=actuator.damping,
                effort_limit=actuator.effort_limit,
                default_pos=actuator.default_pos,
                action_scale=actuator.action_scale,
                index=index,
            )
        )
    return actuators


def _bind_observations(
    config_observations: tuple[ObservationConfig, ...],
    joint_by_name: Mapping[str, tuple[int, JointTopology]],
    body_index_by_name: Mapping[str, int],
    root_body_index: int,
) -> list[ObservationSpec]:
    observations: list[ObservationSpec] = []
    seen_observation_keys: set[tuple[str, str, ObsType]] = set()
    for index, observation in enumerate(config_observations):
        observation_key = (observation.target_kind, observation.target, observation.type)
        if observation_key in seen_observation_keys:
            raise ConfigError(
                f"observation '{observation.type.value}:{observation.target}' is declared more than once",
                code="DUPLICATE_OBSERVATION",
                path=f"observations[{index}]",
            )
        seen_observation_keys.add(observation_key)
        if observation.target_kind == "joint":
            joint_index, joint = _resolve_joint(observation.target, joint_by_name, f"observations[{index}].joint")
            if observation.type not in {ObsType.JOINT_POSITION, ObsType.JOINT_VELOCITY}:
                raise ConfigError(
                    "body observation type must use body target",
                    code="OBSERVATION_TARGET_MISMATCH",
                    path=f"observations[{index}].target",
                )
            unit = joint.unit if observation.type is ObsType.JOINT_POSITION else f"{joint.unit}/s"
            observations.append(
                ObservationSpec(
                    observation.type,
                    observation.target,
                    "joint",
                    joint.child_body_index,
                    joint_index,
                    unit,
                    index,
                )
            )
        else:
            body_index = _resolve_body(observation.target, body_index_by_name, index)
            if observation.type in {ObsType.JOINT_POSITION, ObsType.JOINT_VELOCITY}:
                raise ConfigError(
                    "joint observation type must use joint target",
                    code="OBSERVATION_TARGET_MISMATCH",
                    path=f"observations[{index}].target",
                )
            if observation.type is ObsType.TERRAIN_HEIGHT and body_index != root_body_index:
                raise ConfigError(
                    "terrain_height must target the topology root body",
                    code="OBSERVATION_TARGET_MISMATCH",
                    path=f"observations[{index}].target",
                )
            unit = _BODY_OBS_UNITS[observation.type]
            observations.append(
                ObservationSpec(observation.type, observation.target, "body", body_index, None, unit, index)
            )
    return observations


def _resolve_joint_reset_target(
    target: ResetTarget,
    index: int,
    joint_by_name: Mapping[str, tuple[int, JointTopology]],
    position_reference_by_joint: Mapping[int, float],
) -> tuple[int | None, int | None, str, float]:
    assert target.joint is not None
    reset_joint_index, resolved_joint = _resolve_joint(
        target.joint, joint_by_name, f"reset.distributions[{index}].joint"
    )
    unit = resolved_joint.unit if target.target_type is ResetTargetType.JOINT_POSITION else f"{resolved_joint.unit}/s"
    if len(target.bounds) != 1:
        raise ConfigError(
            "joint reset targets must contain one scalar",
            code="RESET_TARGET_DIMENSION_MISMATCH",
            path=f"reset.distributions[{index}].distribution",
        )
    reference = (
        position_reference_by_joint.get(reset_joint_index, resolved_joint.default_position)
        if target.target_type is ResetTargetType.JOINT_POSITION
        else 0.0
    )
    if (
        target.target_type is ResetTargetType.JOINT_POSITION
        and resolved_joint.lower_limit is not None
        and resolved_joint.upper_limit is not None
        and (
            reference + target.bounds[0][0] < resolved_joint.lower_limit
            or reference + target.bounds[0][1] > resolved_joint.upper_limit
        )
    ):
        raise ConfigError(
            "joint reset position is outside the reflected joint limits",
            code="RESET_POSITION_OUT_OF_RANGE",
            path=f"reset.distributions[{index}].distribution",
        )
    return reset_joint_index, None, unit, reference


def _resolve_root_reset_target(
    target: ResetTarget,
    index: int,
    topology: RobotTopology,
) -> tuple[int | None, int | None, str, float]:
    if topology.fixed_base:
        raise ConfigError(
            "fixed base does not accept root reset",
            code="FIXED_BASE_ROOT_RESET",
            path=f"reset.distributions[{index}]",
        )
    unit = "m,quat_xyzw" if target.target_type is ResetTargetType.ROOT_POSE else "m/s,rad/s"
    expected_width = 7 if target.target_type is ResetTargetType.ROOT_POSE else 6
    if len(target.bounds) != expected_width:
        raise ConfigError(
            f"{target.target_type.value} reset requires {expected_width} scalars",
            code="RESET_TARGET_DIMENSION_MISMATCH",
            path=f"reset.distributions[{index}].distribution",
        )
    return None, topology.root_body_index, unit, 0.0


def _bind_reset_targets(
    distributions: tuple[ResetTarget, ...],
    joint_by_name: Mapping[str, tuple[int, JointTopology]],
    position_reference_by_joint: Mapping[int, float],
    topology: RobotTopology,
) -> list[BoundResetTarget]:
    reset_targets: list[BoundResetTarget] = []
    seen_reset_keys: set[str] = set()
    for index, target in enumerate(distributions):
        if target.joint is not None:
            reset_joint_index, reset_body_index, unit, reference = _resolve_joint_reset_target(
                target, index, joint_by_name, position_reference_by_joint
            )
        else:
            reset_joint_index, reset_body_index, unit, reference = _resolve_root_reset_target(target, index, topology)
        if target.wire_key in seen_reset_keys:
            raise ConfigError(
                "reset target is declared more than once",
                code="DUPLICATE_RESET_TARGET",
                path=f"reset.distributions[{index}]",
            )
        seen_reset_keys.add(target.wire_key)
        for component_index, (lower, upper) in enumerate(target.bounds):
            reset_targets.append(
                BoundResetTarget(
                    target_type=target.target_type,
                    joint=target.joint,
                    joint_index=reset_joint_index,
                    body_index=reset_body_index,
                    unit=unit,
                    reference=reference,
                    lower=lower,
                    upper=upper,
                    stream_id=target.stream_id,
                    index=len(reset_targets),
                    component_index=component_index,
                    component_count=len(target.bounds),
                )
            )
    return reset_targets


def _validate_actuator_default_positions(actuators: list[ActuatorSpec], topology: RobotTopology) -> None:
    for index, bound_actuator in enumerate(actuators):
        joint = topology.joints[bound_actuator.joint_index]
        if (
            joint.lower_limit is not None
            and joint.upper_limit is not None
            and not joint.lower_limit <= bound_actuator.default_pos <= joint.upper_limit
        ):
            raise ConfigError(
                "actuator default_pos is outside the reflected joint limits",
                code="DEFAULT_POSITION_OUT_OF_RANGE",
                path=f"actuators[{index}].default_pos",
            )


def merge_robot_spec(config: RobotConfig, topology: RobotTopology) -> RobotSpec:
    """Merge declared semantics with reflected topology into a ``RobotSpec``."""
    joint_by_name, body_index_by_name = _index_topology(topology)
    actuators = _bind_actuators(config.actuators, joint_by_name)
    observations = _bind_observations(config.observations, joint_by_name, body_index_by_name, topology.root_body_index)
    position_reference_by_joint = {actuator.joint_index: actuator.default_pos for actuator in actuators}
    reset_targets = _bind_reset_targets(
        config.reset.distributions, joint_by_name, position_reference_by_joint, topology
    )
    _validate_actuator_default_positions(actuators, topology)
    return RobotSpec(tuple(actuators), tuple(observations), tuple(reset_targets), topology.body_names, topology)


def _resolve_joint(
    joint: str,
    joint_by_name: Mapping[str, tuple[int, JointTopology]],
    path: str,
) -> tuple[int, JointTopology]:
    if joint not in joint_by_name:
        raise ConfigError(f"joint '{joint}' is not present in the reflected topology", code="UNKNOWN_JOINT", path=path)
    return joint_by_name[joint]


def _resolve_body(body: str, body_index_by_name: Mapping[str, int], index: int) -> int:
    if body not in body_index_by_name:
        raise ConfigError(
            f"body '{body}' is not present in the reflected topology",
            code="UNKNOWN_BODY",
            path=f"observations[{index}].target",
        )
    return body_index_by_name[body]


__all__ = [
    "ActuatorConfig",
    "ActuatorSpec",
    "BoundResetTarget",
    "ConstraintFrame",
    "JointTopology",
    "ObsType",
    "ObservationConfig",
    "ObservationSpec",
    "ROBOT_CONFIG_FILENAME",
    "ResetConfig",
    "ResetTarget",
    "ResetTargetType",
    "RobotConfig",
    "RobotSpec",
    "RobotTopology",
    "load_robot_config",
    "merge_robot_spec",
    "parse_robot_config",
]
