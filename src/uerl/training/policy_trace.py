"""Task-side YAML traces and conservative Task/UE policy-frame comparisons."""

from __future__ import annotations

from collections.abc import Mapping, Sequence
from pathlib import Path

import yaml

from ..core.direct.robot_action import ROBOT_ACTUATOR_TARGET_FIELD
from .policy_trace_compare import (
    _ONNX_SHA1_PATTERN,
    _TRACE_SCHEMA_VERSION,
    _as_dict,
    _as_float_seq,
    _as_mapping,
    _as_named_float_seqs,
    compare_policy_traces,
)


class TaskPolicyTraceRecorder:
    """Collect one-Slot DirectEnv rows and write a project YAML trace on finish."""

    def __init__(
        self,
        path: Path,
        *,
        source: Mapping[str, object],
        clock: Mapping[str, object],
        actor_observation_groups: Sequence[str],
    ) -> None:
        self.path = Path(path)
        if self.path.exists():
            raise FileExistsError(f"trace already exists: {self.path}")
        self.source = _as_dict(_yaml_value(source), "source")
        self.clock = _as_dict(_yaml_value(clock), "clock")
        self.actor_observation_groups = tuple(actor_observation_groups)
        self.deployment_state_fields: tuple[str, ...] = ()
        self.records: list[dict[str, object]] = []
        self._finished = False

    def record_step(self, step: Mapping[str, object]) -> None:
        """Store a decision input and its separate pre-reset transition result."""

        if self._finished:
            raise RuntimeError("cannot record a step after the trace is finished")
        record = _as_dict(_yaml_value(step), "step")
        input_row = _as_dict(record["input"], "record.input")
        groups = _as_named_float_seqs(input_row["observation_groups"], "observation_groups")
        absent = [name for name in self.actor_observation_groups if name not in groups]
        if absent:
            raise ValueError(f"Task trace is missing actor observation groups: {absent}")
        input_row["observation"] = [float(value) for group in self.actor_observation_groups for value in groups[group]]
        record["kind"] = "step"
        record["sequence"] = len(self.records) + 1
        self.records.append(record)

    def set_policy_fingerprint(self, onnx_sha1: str) -> None:
        """Attach the exported ONNX identity before the first policy step."""

        if self._finished or self.records:
            raise RuntimeError("policy fingerprint must be set before recording steps")
        if not _ONNX_SHA1_PATTERN.fullmatch(onnx_sha1):
            raise ValueError("policy ONNX fingerprint must be a 40-character lowercase SHA-1")
        self.source["policy_onnx_sha1"] = onnx_sha1

    def set_deployment_state_fields(self, fields: Sequence[str]) -> None:
        """Record the exact state fields selected by the bound deployment plan."""

        if self._finished or self.records:
            raise RuntimeError("deployment state fields must be set before recording steps")
        normalized = tuple(fields)
        if not normalized or any(not isinstance(name, str) or not name for name in normalized):
            raise ValueError("deployment state fields must be a non-empty sequence of names")
        if len(set(normalized)) != len(normalized):
            raise ValueError("deployment state fields must be unique")
        self.deployment_state_fields = normalized

    def finish(self, *, complete: bool) -> Path:
        """Persist the trace and say whether the requested evaluation finished."""

        if self._finished:
            return self.path
        field_layout = _task_field_layout(
            self.records,
            self.actor_observation_groups,
            self.deployment_state_fields,
        )
        payload = {
            "schema_version": _TRACE_SCHEMA_VERSION,
            "source": {"side": "task", **self.source},
            "clock": self.clock,
            "actor_observation_groups": list(self.actor_observation_groups),
            "field_layout": field_layout,
            "status": "complete" if complete else "incomplete",
            "records": self.records,
        }
        self.path.parent.mkdir(parents=True, exist_ok=True)
        with self.path.open("x", encoding="utf-8") as trace_file:
            trace_file.write(yaml.safe_dump(payload, sort_keys=False, allow_unicode=True))
        self._finished = True
        return self.path


def _task_field_layout(
    records: Sequence[Mapping[str, object]],
    actor_observation_groups: Sequence[str],
    deployment_state_fields: Sequence[str],
) -> dict[str, object]:
    layout: dict[str, object] = {
        "deployment_state_fields": list(deployment_state_fields),
    }
    if not records:
        return layout
    first = records[0]
    input_row = _as_mapping(first["input"])
    action = _as_mapping(first["action"])
    physical_commands = _as_named_float_seqs(action["physical_commands"])
    layout.update(
        {
            "raw_state_fields": _named_widths(_as_named_float_seqs(input_row["raw_state"], "raw_state")),
            "observation_groups": _named_widths(
                _as_named_float_seqs(input_row["observation_groups"], "observation_groups")
            ),
            "actor_observation_width": len(_as_float_seq(input_row["observation"], "observation")),
            "actor_observation_groups": list(actor_observation_groups),
            "previous_action_width": len(_as_float_seq(input_row["previous_action"], "previous_action")),
            "action_width": len(_as_float_seq(action["policy_action"], "policy_action")),
            "actuator_target_width": len(physical_commands[ROBOT_ACTUATOR_TARGET_FIELD]),
        }
    )
    return layout


def _named_widths(values: Mapping[str, Sequence[object]]) -> list[dict[str, object]]:
    return [{"name": name, "width": len(value)} for name, value in values.items()]


def _yaml_value(value: object) -> object:
    if isinstance(value, Path):
        return value.as_posix()
    if isinstance(value, Mapping):
        return {str(key): _yaml_value(item) for key, item in value.items()}
    if isinstance(value, (tuple, list)):
        return [_yaml_value(item) for item in value]
    if isinstance(value, (str, int, float, bool)) or value is None:
        return value
    raise TypeError(f"trace value is not a YAML scalar/container: {type(value).__name__}")


__all__ = ["TaskPolicyTraceRecorder", "compare_policy_traces"]
