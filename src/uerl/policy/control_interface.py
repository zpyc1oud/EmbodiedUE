"""Gameplay control-interface schema models for ``.uerlpol`` artifacts."""

from __future__ import annotations

from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from typing import Any, Final, Literal

from uerl.errors import ConfigError

from ._validation import (
    _reject_unknown_keys,
    _require_mapping,
    _validate_finite_float_tuple,
    _validate_unit_tuple,
)

CONTROL_COORDINATE_FRAME: Final[str] = "ue_left_handed_z_up"
_CONTROL_INTERFACE_KEYS: Final[frozenset[str]] = frozenset(
    {"kind", "coordinate_frame", "channels", "locomotion"}
)
_CHANNEL_KEYS: Final[frozenset[str]] = frozenset(
    {"name", "width", "default_values", "recommended_min", "recommended_max", "units"}
)
_LOCOMOTION_KEYS: Final[frozenset[str]] = frozenset(
    {"channel", "forward_index", "lateral_index", "yaw_rate_index"}
)
_CONTROL_KINDS: Final[frozenset[str]] = frozenset({"planar_locomotion", "custom"})


@dataclass(frozen=True, slots=True)
class ControlChannelSpec:
    """Declarative specification for one external command input channel."""

    name: str
    width: int
    default_values: tuple[float, ...]
    recommended_min: tuple[float, ...]
    recommended_max: tuple[float, ...]
    units: tuple[str, ...]

    def __post_init__(self) -> None:
        if not isinstance(self.name, str) or not self.name:
            raise ConfigError(
                "control channel name must be a non-empty string",
                code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                path="control_interface.channels.name",
            )
        if type(self.width) is not int or isinstance(self.width, bool) or self.width < 1:
            raise ConfigError(
                "control channel width must be a positive integer",
                code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                path="control_interface.channels.width",
            )
        defaults = _validate_finite_float_tuple(
            self.default_values,
            width=self.width,
            path=f"control_interface.channels.{self.name}.default_values",
        )
        rec_min = _validate_finite_float_tuple(
            self.recommended_min,
            width=self.width,
            path=f"control_interface.channels.{self.name}.recommended_min",
        )
        rec_max = _validate_finite_float_tuple(
            self.recommended_max,
            width=self.width,
            path=f"control_interface.channels.{self.name}.recommended_max",
        )
        units = _validate_unit_tuple(
            self.units,
            width=self.width,
            path=f"control_interface.channels.{self.name}.units",
        )
        for index in range(self.width):
            if not (rec_min[index] <= defaults[index] <= rec_max[index]):
                raise ConfigError(
                    f"control channel {self.name!r}[{index}] violates recommended_min <= default <= recommended_max",
                    code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                    path=f"control_interface.channels.{self.name}",
                )
        object.__setattr__(self, "default_values", defaults)
        object.__setattr__(self, "recommended_min", rec_min)
        object.__setattr__(self, "recommended_max", rec_max)
        object.__setattr__(self, "units", units)

    def to_json(self) -> dict[str, Any]:
        return {
            "name": self.name,
            "width": self.width,
            "default_values": list(self.default_values),
            "recommended_min": list(self.recommended_min),
            "recommended_max": list(self.recommended_max),
            "units": list(self.units),
        }

    @classmethod
    def from_json(cls, payload: Mapping[str, Any], *, path: str) -> ControlChannelSpec:
        mapping = _require_mapping(payload, path=path)
        _reject_unknown_keys(mapping, _CHANNEL_KEYS, path=path)
        for key in _CHANNEL_KEYS:
            if key not in mapping:
                raise ConfigError(
                    f"missing required field '{key}'",
                    code="ARTIFACT_MISSING_FIELD",
                    path=f"{path}.{key}",
                )
        for key in ("default_values", "recommended_min", "recommended_max", "units"):
            if not isinstance(mapping[key], list):
                raise ConfigError(
                    f"{path}.{key} must be a list",
                    code="ARTIFACT_TYPE_MISMATCH",
                    path=f"{path}.{key}",
                )
        return cls(
            name=mapping["name"],
            width=mapping["width"],
            default_values=tuple(mapping["default_values"]),
            recommended_min=tuple(mapping["recommended_min"]),
            recommended_max=tuple(mapping["recommended_max"]),
            units=tuple(mapping["units"]),
        )


@dataclass(frozen=True, slots=True)
class LocomotionMapping:
    """Index mapping from a planar locomotion control channel to forward/lateral/yaw axes."""

    channel: str
    forward_index: int
    yaw_rate_index: int
    lateral_index: int | None = None

    def __post_init__(self) -> None:
        if not isinstance(self.channel, str) or not self.channel:
            raise ConfigError(
                "locomotion.channel must be a non-empty string",
                code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                path="control_interface.locomotion.channel",
            )
        for field_name, index in (
            ("forward_index", self.forward_index),
            ("yaw_rate_index", self.yaw_rate_index),
        ):
            if type(index) is not int or isinstance(index, bool) or index < 0:
                raise ConfigError(
                    f"locomotion.{field_name} must be a non-negative integer",
                    code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                    path=f"control_interface.locomotion.{field_name}",
                )
        if self.lateral_index is not None:
            if type(self.lateral_index) is not int or isinstance(self.lateral_index, bool) or self.lateral_index < 0:
                raise ConfigError(
                    "locomotion.lateral_index must be a non-negative integer or null",
                    code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                    path="control_interface.locomotion.lateral_index",
                )
        indices = [self.forward_index, self.yaw_rate_index]
        if self.lateral_index is not None:
            indices.append(self.lateral_index)
        if len(set(indices)) != len(indices):
            raise ConfigError(
                "locomotion axis indices must be distinct",
                code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                path="control_interface.locomotion",
            )

    def to_json(self) -> dict[str, Any]:
        return {
            "channel": self.channel,
            "forward_index": self.forward_index,
            "lateral_index": self.lateral_index,
            "yaw_rate_index": self.yaw_rate_index,
        }

    @classmethod
    def from_json(cls, payload: Mapping[str, Any], *, path: str) -> LocomotionMapping:
        mapping = _require_mapping(payload, path=path)
        _reject_unknown_keys(mapping, _LOCOMOTION_KEYS, path=path)
        for key in ("channel", "forward_index", "yaw_rate_index"):
            if key not in mapping:
                raise ConfigError(
                    f"missing required field '{key}'",
                    code="ARTIFACT_MISSING_FIELD",
                    path=f"{path}.{key}",
                )
        return cls(
            channel=mapping["channel"],
            forward_index=mapping["forward_index"],
            yaw_rate_index=mapping["yaw_rate_index"],
            lateral_index=mapping.get("lateral_index"),
        )


@dataclass(frozen=True, slots=True)
class ControlInterface:
    """Game-facing control interface contract carried by a policy artifact."""

    kind: Literal["planar_locomotion", "custom"]
    coordinate_frame: str = CONTROL_COORDINATE_FRAME
    channels: tuple[ControlChannelSpec, ...] = ()
    locomotion: LocomotionMapping | None = None

    def __post_init__(self) -> None:
        if not isinstance(self.kind, str) or self.kind not in _CONTROL_KINDS:
            raise ConfigError(
                f"unsupported control_interface kind {self.kind!r}",
                code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                path="control_interface.kind",
            )
        if not isinstance(self.coordinate_frame, str) or self.coordinate_frame != CONTROL_COORDINATE_FRAME:
            raise ConfigError(
                f"unsupported coordinate_frame {self.coordinate_frame!r}; expected {CONTROL_COORDINATE_FRAME!r}",
                code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                path="control_interface.coordinate_frame",
            )
        if isinstance(self.channels, (str, bytes, Mapping)) or not isinstance(self.channels, Sequence):
            raise ConfigError(
                "control_interface.channels must be a sequence",
                code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                path="control_interface.channels",
            )
        channels = tuple(self.channels)
        by_name: dict[str, ControlChannelSpec] = {}
        for index, channel in enumerate(channels):
            if not isinstance(channel, ControlChannelSpec):
                raise ConfigError(
                    "control_interface.channels entries must be ControlChannelSpec instances",
                    code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                    path=f"control_interface.channels[{index}]",
                )
            if channel.name in by_name:
                raise ConfigError(
                    f"duplicate control channel name {channel.name!r}",
                    code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                    path=f"control_interface.channels[{index}].name",
                )
            by_name[channel.name] = channel
        object.__setattr__(self, "channels", channels)

        if self.kind == "planar_locomotion":
            if not isinstance(self.locomotion, LocomotionMapping):
                raise ConfigError(
                    "planar_locomotion requires a locomotion mapping",
                    code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                    path="control_interface.locomotion",
                )
            target = by_name.get(self.locomotion.channel)
            if target is None:
                raise ConfigError(
                    f"locomotion channel {self.locomotion.channel!r} is not declared in channels",
                    code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                    path="control_interface.locomotion.channel",
                )
            axis_indices: tuple[tuple[str, int | None], ...] = (
                ("forward_index", self.locomotion.forward_index),
                ("yaw_rate_index", self.locomotion.yaw_rate_index),
                ("lateral_index", self.locomotion.lateral_index),
            )
            for field_name, axis_index in axis_indices:
                if axis_index is not None and not (0 <= axis_index < target.width):
                    raise ConfigError(
                        f"locomotion.{field_name} {axis_index} out of bounds for channel "
                        f"{target.name!r} width {target.width}",
                        code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                        path=f"control_interface.locomotion.{field_name}",
                    )
            if target.units[self.locomotion.forward_index] != "m/s":
                raise ConfigError(
                    "locomotion forward_index unit must be 'm/s'",
                    code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                    path="control_interface.locomotion.forward_index",
                )
            if target.units[self.locomotion.yaw_rate_index] != "rad/s":
                raise ConfigError(
                    "locomotion yaw_rate_index unit must be 'rad/s'",
                    code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                    path="control_interface.locomotion.yaw_rate_index",
                )
            if (
                self.locomotion.lateral_index is not None
                and target.units[self.locomotion.lateral_index] != "m/s"
            ):
                raise ConfigError(
                    "locomotion lateral_index unit must be 'm/s'",
                    code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                    path="control_interface.locomotion.lateral_index",
                )
        elif self.locomotion is not None:
            raise ConfigError(
                "custom control_interface must not declare locomotion",
                code="ARTIFACT_CONTROL_INTERFACE_INVALID",
                path="control_interface.locomotion",
            )

    def to_json(self) -> dict[str, Any]:
        return {
            "kind": self.kind,
            "coordinate_frame": self.coordinate_frame,
            "channels": [channel.to_json() for channel in self.channels],
            "locomotion": None if self.locomotion is None else self.locomotion.to_json(),
        }

    @classmethod
    def from_json(cls, payload: Mapping[str, Any], *, path: str = "control_interface") -> ControlInterface:
        mapping = _require_mapping(payload, path=path)
        _reject_unknown_keys(mapping, _CONTROL_INTERFACE_KEYS, path=path)
        for key in ("kind", "coordinate_frame", "channels"):
            if key not in mapping:
                raise ConfigError(
                    f"missing required field '{key}'",
                    code="ARTIFACT_MISSING_FIELD",
                    path=f"{path}.{key}",
                )
        raw_channels = mapping["channels"]
        if not isinstance(raw_channels, list):
            raise ConfigError(
                f"{path}.channels must be a list",
                code="ARTIFACT_TYPE_MISMATCH",
                path=f"{path}.channels",
            )
        channels = tuple(
            ControlChannelSpec.from_json(entry, path=f"{path}.channels[{index}]")
            for index, entry in enumerate(raw_channels)
        )
        raw_locomotion = mapping.get("locomotion")
        locomotion = (
            None
            if raw_locomotion is None
            else LocomotionMapping.from_json(raw_locomotion, path=f"{path}.locomotion")
        )
        return cls(
            kind=mapping["kind"],
            coordinate_frame=mapping["coordinate_frame"],
            channels=channels,
            locomotion=locomotion,
        )

