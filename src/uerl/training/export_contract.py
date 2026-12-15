"""Persist and reload compiled task export contracts for offline .uerlpol export."""

from __future__ import annotations

import os
import tempfile
from collections.abc import Mapping
from dataclasses import dataclass
from pathlib import Path
from types import MappingProxyType
from typing import Any, Final

import yaml

from ..core.codec import sha256_json
from ..core.config.configspec import configspec, from_mapping, spec_field, to_dict
from ..core.config.yaml_loader import load_unique_yaml
from ..core.inputs import ResolvedInput
from ..core.inputs.serialization import input_contract, parse_input_contract
from ..core.mdp.plan import ActionPlan, ObservationPlan
from ..errors import BridgeProtocolError, ConfigError
from ..policy.artifact import ArtifactTiming, ControlInterface, RobotRuntime
from .runs import best_checkpoint

EXPORT_CONTRACT_FILENAME: Final[str] = "export_contract.yaml"
EXPORT_CONTRACT_SCHEMA_VERSION: Final[int] = 4
EXPORT_BINDING_KEY: Final[str] = "uerl_export_binding_sha256"
_CONTRACT_KEYS: Final[frozenset[str]] = frozenset(
    {
        "schema_version",
        "task_id",
        "robot_id",
        "observation_plan",
        "action_plan",
        "input_contract",
        "observation_group_widths",
        "num_actions",
        "control_interface",
        "robot_runtime",
        "timing",
        "actor",
        "binding_sha256",
    }
)


def _contract_error(message: str, *, code: str = "EXPORT_CONTRACT_INVALID", path: str = "") -> ConfigError:
    return ConfigError(message, code=code, path=path)


def _require_nonempty_str(value: object, *, path: str) -> str:
    if not isinstance(value, str) or not value.strip():
        raise _contract_error(f"{path} must be a non-empty string", path=path)
    return value


def _require_positive_int(value: object, *, path: str) -> int:
    if type(value) is not int or value <= 0:
        raise _contract_error(f"{path} must be a positive integer", path=path)
    return value


@configspec
class ActorRecipe:
    class_name: str = spec_field(min_length=1)
    hidden_dims: tuple[int, ...] = spec_field(min_length=1, item_gt=0)
    activation: str = spec_field(min_length=1)
    obs_normalization: bool = spec_field()
    obs_groups: tuple[str, ...] = spec_field(min_length=1)

    @classmethod
    def from_train_config(cls, train_config: Mapping[str, Any]) -> ActorRecipe:
        actor = train_config["actor"]
        return cls(
            class_name=actor["class_name"],
            hidden_dims=tuple(actor["hidden_dims"]),
            activation=actor["activation"],
            obs_normalization=actor["obs_normalization"],
            obs_groups=tuple(train_config["obs_groups"]["actor"]),
        )


@dataclass(frozen=True, slots=True)
class ExportContract:
    """Resolved plans, input contract, and tensor widths needed for offline export."""

    task_id: str
    robot_id: str
    observation_plan: ObservationPlan
    action_plan: ActionPlan
    input_requirements: tuple[ResolvedInput, ...]
    observation_group_widths: Mapping[str, int]
    num_actions: int
    control_interface: ControlInterface
    robot_runtime: RobotRuntime
    timing: ArtifactTiming
    actor: ActorRecipe
    schema_version: int = EXPORT_CONTRACT_SCHEMA_VERSION

    def __post_init__(self) -> None:
        if type(self.schema_version) is not int or self.schema_version != EXPORT_CONTRACT_SCHEMA_VERSION:
            raise _contract_error(
                f"unsupported export contract schema version {self.schema_version!r}",
                code="UNSUPPORTED_EXPORT_CONTRACT_SCHEMA",
                path="schema_version",
            )
        _require_nonempty_str(self.task_id, path="task_id")
        _require_nonempty_str(self.robot_id, path="robot_id")
        num_actions = _require_positive_int(self.num_actions, path="num_actions")
        if num_actions != self.action_plan.policy_width:
            raise _contract_error(
                f"num_actions ({num_actions}) != action_plan.policy_width ({self.action_plan.policy_width})",
                path="num_actions",
            )
        frozen_inputs = tuple(self.input_requirements)
        object.__setattr__(self, "input_requirements", frozen_inputs)

        if not self.observation_group_widths:
            raise _contract_error("observation_group_widths must be non-empty", path="observation_group_widths")
        widths: dict[str, int] = {}
        for name, width in self.observation_group_widths.items():
            key = _require_nonempty_str(name, path="observation_group_widths")
            widths[key] = _require_positive_int(width, path=f"observation_group_widths.{key}")
        for group_name, declared_width in self.observation_plan.group_widths.items():
            if group_name not in widths:
                raise _contract_error(
                    f"observation_group_widths missing plan group {group_name!r}",
                    path=f"observation_group_widths.{group_name}",
                )
            if widths[group_name] != declared_width:
                raise _contract_error(
                    f"observation_group_widths.{group_name} ({widths[group_name]}) != "
                    f"observation_plan.group_widths ({declared_width})",
                    path=f"observation_group_widths.{group_name}",
                )
        object.__setattr__(self, "observation_group_widths", MappingProxyType(widths))
        if not isinstance(self.control_interface, ControlInterface):
            raise _contract_error(
                "control_interface must be a ControlInterface",
                path="control_interface",
            )

    @property
    def binding_sha256(self) -> str:
        try:
            return sha256_json(_contract_payload(self))
        except BridgeProtocolError as exc:
            raise _contract_error(f"invalid export binding: {exc}", path="binding_sha256") from exc


def _contract_payload(contract: ExportContract) -> dict[str, object]:
    return {
        "schema_version": contract.schema_version,
        "task_id": contract.task_id,
        "robot_id": contract.robot_id,
        "observation_plan": contract.observation_plan.to_json(),
        "action_plan": contract.action_plan.to_json(),
        "input_contract": input_contract(contract.input_requirements),
        "observation_group_widths": dict(contract.observation_group_widths),
        "num_actions": contract.num_actions,
        "control_interface": contract.control_interface.to_json(),
        "robot_runtime": contract.robot_runtime.to_json(),
        "timing": contract.timing.to_json(),
        "actor": to_dict(contract.actor),
    }


def export_contract_to_yaml(contract: ExportContract) -> str:
    payload = _contract_payload(contract)
    payload["binding_sha256"] = contract.binding_sha256
    try:
        return yaml.safe_dump(payload, allow_unicode=True, default_flow_style=False, sort_keys=False)
    except yaml.YAMLError as exc:
        raise _contract_error(f"cannot serialize export contract as YAML: {exc}") from exc


def export_contract_from_yaml(text: str, *, path: str = EXPORT_CONTRACT_FILENAME) -> ExportContract:
    try:
        payload = load_unique_yaml(text)
    except (yaml.YAMLError, TypeError, ValueError) as exc:
        raise _contract_error(f"invalid export contract YAML: {exc}", path=path) from exc
    if not isinstance(payload, Mapping):
        raise _contract_error("export contract YAML must be a mapping", path=path)
    if "schema_version" not in payload:
        raise _contract_error(
            "export contract is missing fields: schema_version",
            path=path,
        )
    schema_version = payload["schema_version"]
    if type(schema_version) is not int:
        raise _contract_error("schema_version must be an integer", path=f"{path}.schema_version")
    if schema_version != EXPORT_CONTRACT_SCHEMA_VERSION:
        raise _contract_error(
            f"unsupported export contract schema version {schema_version}; cannot verify the export binding. "
            "Use the original matching version or resume a compatible checkpoint with the original "
            "settings into a new Run, then export its new checkpoint",
            code="UNSUPPORTED_EXPORT_CONTRACT_SCHEMA",
            path=f"{path}.schema_version",
        )
    unknown = sorted(str(key) for key in (set(payload) - _CONTRACT_KEYS))
    if unknown:
        raise _contract_error(
            f"export contract has unknown fields: {', '.join(unknown)}",
            path=path,
        )
    missing = sorted(_CONTRACT_KEYS - set(payload))
    if missing:
        raise _contract_error(
            f"export contract is missing fields: {', '.join(missing)}",
            path=path,
        )
    task_id = _require_nonempty_str(payload["task_id"], path=f"{path}.task_id")
    robot_id = _require_nonempty_str(payload["robot_id"], path=f"{path}.robot_id")

    obs_raw = payload["observation_plan"]
    if not isinstance(obs_raw, Mapping):
        raise _contract_error("observation_plan must be a mapping", path=f"{path}.observation_plan")
    observation_plan = ObservationPlan.from_json(obs_raw)

    action_raw = payload["action_plan"]
    if not isinstance(action_raw, Mapping):
        raise _contract_error("action_plan must be a mapping", path=f"{path}.action_plan")
    action_plan = ActionPlan.from_json(action_raw)

    input_requirements = parse_input_contract(payload["input_contract"])

    widths_raw = payload["observation_group_widths"]
    if not isinstance(widths_raw, Mapping):
        raise _contract_error("observation_group_widths must be a mapping", path=f"{path}.observation_group_widths")
    observation_group_widths: dict[str, int] = {}
    for raw_key, raw_width in widths_raw.items():
        group_name = _require_nonempty_str(raw_key, path=f"{path}.observation_group_widths")
        observation_group_widths[group_name] = _require_positive_int(
            raw_width,
            path=f"{path}.observation_group_widths.{group_name}",
        )

    num_actions = _require_positive_int(payload["num_actions"], path=f"{path}.num_actions")
    ci_raw = payload["control_interface"]
    if not isinstance(ci_raw, Mapping):
        raise _contract_error("control_interface must be a mapping", path=f"{path}.control_interface")
    control_interface = ControlInterface.from_json(ci_raw, path=f"{path}.control_interface")
    contract = ExportContract(
        task_id=task_id,
        robot_id=robot_id,
        observation_plan=observation_plan,
        action_plan=action_plan,
        input_requirements=input_requirements,
        observation_group_widths=observation_group_widths,
        num_actions=num_actions,
        control_interface=control_interface,
        robot_runtime=RobotRuntime.from_json(payload["robot_runtime"]),
        timing=ArtifactTiming.from_json(payload["timing"]),
        actor=from_mapping(ActorRecipe, payload["actor"], path=f"{path}.actor"),
        schema_version=schema_version,
    )
    if payload["binding_sha256"] != contract.binding_sha256:
        raise _contract_error(
            "export binding does not match the recorded policy; restore the original export_contract.yaml",
            code="EXPORT_CONTRACT_MISMATCH",
            path=f"{path}.binding_sha256",
        )
    return contract


def write_export_contract(path: Path, contract: ExportContract) -> Path:
    serialized = export_contract_to_yaml(contract)
    target = path
    target.parent.mkdir(parents=True, exist_ok=True)
    temporary: Path | None = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="w",
            encoding="utf-8",
            dir=target.parent,
            prefix=f".{target.name}.",
            suffix=".tmp",
            delete=False,
        ) as stream:
            temporary = Path(stream.name)
            stream.write(serialized)
            if not serialized.endswith("\n"):
                stream.write("\n")
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, target)
    finally:
        if temporary is not None and temporary.exists():
            temporary.unlink()
    return target


def load_export_contract(path: Path) -> ExportContract:
    try:
        text = path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as exc:
        raise _contract_error(f"cannot read export contract: {exc}", path=str(path)) from exc
    return export_contract_from_yaml(text, path=str(path))


def record_training_contract(run_directory: Path, contract: ExportContract | None) -> None:
    path = run_directory / EXPORT_CONTRACT_FILENAME
    if path.exists():
        if contract is not None and load_export_contract(path).binding_sha256 == contract.binding_sha256:
            return
    elif contract is None:
        return
    elif best_checkpoint(run_directory) is None:
        write_export_contract(path, contract)
        return
    raise _contract_error(
        "existing Run checkpoints and export declarations cannot be safely reused; choose a new --run-dir",
        code="EXPORT_CONTRACT_CONFLICT",
        path="logging.run_directory",
    )


__all__ = [
    "EXPORT_BINDING_KEY",
    "EXPORT_CONTRACT_FILENAME",
    "EXPORT_CONTRACT_SCHEMA_VERSION",
    "ActorRecipe",
    "ExportContract",
    "export_contract_from_yaml",
    "export_contract_to_yaml",
    "load_export_contract",
    "record_training_contract",
    "write_export_contract",
]
