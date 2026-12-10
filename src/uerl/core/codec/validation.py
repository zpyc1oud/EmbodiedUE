"""Pure protocol DTO validation helpers for SocketBridge Initialize exchanges."""

from __future__ import annotations

import math
from collections.abc import Mapping
from typing import Any

from ...errors import BridgeProtocolError
from ..config.models import DECIMATION_INT32_MAX, DECIMATION_INT32_MIN
from ..config.robot import RobotTopology
from .json import sha256_json

_INITIALIZE_COMMON_FIELDS = frozenset(
    {
        "phase",
        "selected_protocol",
        "build_identity",
        "effective_worker_config",
        "effective_worker_config_hash",
        "available_state_schema",
        "available_action_schema",
        "topology",
        "seed_derivation_version",
    }
)


def _protocol_failure(message: str, *, code: str = "DTO_INVALID", phase: str = "client") -> BridgeProtocolError:
    return BridgeProtocolError(message, code=code, phase=phase)


def validate_topology(topology: Any) -> None:
    """Validate the reflected topology once at the protocol boundary."""

    if not isinstance(topology, Mapping):
        raise _protocol_failure("Initialize topology is invalid")
    try:
        RobotTopology.from_response(topology)
    except (KeyError, TypeError, ValueError) as exc:
        raise _protocol_failure("Initialize topology is invalid") from exc


def _validate_initialize_common(
    response: dict[str, Any],
    *,
    selected_protocol: tuple[int, int],
    phase: str,
    extra_required: frozenset[str] = frozenset(),
) -> dict[str, Any]:
    """Validate protocol, hashes, schemas, and topology shared by describe/commit."""

    required = _INITIALIZE_COMMON_FIELDS | extra_required
    if set(response) - required - {"extensions"} or not required.issubset(response) or response.get("phase") != phase:
        raise _protocol_failure(f"Initialize {phase} response contains invalid fields")
    if response["selected_protocol"] != {
        "major": selected_protocol[0],
        "minor": selected_protocol[1],
    }:
        raise _protocol_failure(f"Initialize {phase} protocol does not match Hello")
    if not isinstance(response["build_identity"], dict) or not isinstance(response["seed_derivation_version"], str):
        raise _protocol_failure("Initialize identity fields have invalid types")
    worker_config = response["effective_worker_config"]
    if not isinstance(worker_config, dict):
        raise _protocol_failure("effective_worker_config must be an object")
    if response["effective_worker_config_hash"] != sha256_json(worker_config):
        raise _protocol_failure("effective_worker_config_hash mismatch")
    if not isinstance(response["available_state_schema"], list) or not isinstance(
        response["available_action_schema"], list
    ):
        raise _protocol_failure("Initialize schemas must be arrays")
    validate_topology(response["topology"])
    return worker_config


def _validate_worker_config(worker_config: Mapping[str, Any]) -> None:
    """Verify the four core Worker execution fields returned by Initialize commit."""

    required = ("num_slots", "physics_dt", "decimation", "world_map")
    if any(key not in worker_config for key in required):
        raise _protocol_failure("effective_worker_config is incomplete")
    num_slots = worker_config["num_slots"]
    physics_dt = worker_config["physics_dt"]
    decimation = worker_config["decimation"]
    world_map = worker_config["world_map"]
    valid_slots = type(num_slots) is int and num_slots >= 1
    valid_dt = isinstance(physics_dt, (int, float)) and not isinstance(physics_dt, bool) and math.isfinite(physics_dt)
    valid_decimation = (
        isinstance(decimation, list)
        and len(decimation) == 2
        and all(type(v) is int and DECIMATION_INT32_MIN <= v <= DECIMATION_INT32_MAX for v in decimation)
        and decimation[0] <= decimation[1]
    )
    valid_map = isinstance(world_map, str) and world_map.startswith("/")
    if not (valid_slots and valid_dt and physics_dt > 0 and valid_decimation and valid_map):
        raise _protocol_failure("effective_worker_config has invalid values")


def validate_initialize_description(
    response: dict[str, Any],
    *,
    selected_protocol: tuple[int, int],
) -> None:
    """Validate the topology/config DTO returned by Initialize describe."""

    _validate_initialize_common(response, selected_protocol=selected_protocol, phase="describe")


def validate_initialize_response(
    response: dict[str, Any],
    *,
    selected_protocol: tuple[int, int],
) -> None:
    """Validate the required Initialize commit DTO before exposing it to Session."""

    worker_config = _validate_initialize_common(
        response,
        selected_protocol=selected_protocol,
        phase="commit",
        extra_required=frozenset({"selected_schemas", "layouts"}),
    )
    _validate_worker_config(worker_config)
    selected_schemas = response["selected_schemas"]
    if not isinstance(selected_schemas, dict) or not all(
        isinstance(selected_schemas.get(key), str) and len(selected_schemas[key]) == 64
        for key in ("state_schema_hash", "action_schema_hash")
    ):
        raise _protocol_failure("Initialize selected schema hashes are invalid")
    if not isinstance(response["layouts"], list):
        raise _protocol_failure("Initialize layouts must be an array")


__all__ = [
    "validate_initialize_description",
    "validate_initialize_response",
    "validate_topology",
]
