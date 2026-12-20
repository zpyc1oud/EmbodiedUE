from __future__ import annotations

from collections.abc import Mapping
from types import SimpleNamespace
from typing import Any
from uuid import UUID

import numpy as np
import pytest
import torch

from kinegen import SessionError, UEWorkerSession
from kinegen.core.codec import FrameHeader, InitializeDescription, InitializeResult
from kinegen.core.config.robot import RobotSpec, RobotTopology
from kinegen.core.direct import InitialState, PhysicalCommandBatch, SessionSchema


def _descriptor(kind: str, payload_length: int, segments: list[dict[str, object]]) -> dict[str, object]:

    return {
        "layout_kind": kind,
        "payload_length": payload_length,
        "layout_id": f"{len(kind):016x}",
        "layout_hash": f"{kind}-trusted-by-test",
        "segments": segments,
    }


def _segment(name: str, dtype: str, shape: list[int], offset: int, byte_length: int) -> dict[str, object]:
    return {"name": name, "dtype": dtype, "shape": shape, "offset": offset, "byte_length": byte_length}


def _schema() -> SessionSchema:
    return SessionSchema(
        (
            {
                "name": "state.value",
                "dtype": "float32",
                "shape": [],
                "unit": "m",
                "frame": "slot/world",
                "semantic": "position",
                "source": "test.robot",
            },
        ),
        (
            {
                "name": "cmd.force",
                "dtype": "float32",
                "shape": [],
                "unit": "N",
                "frame": "slot/world",
                "semantic": "force",
                "source": "test.robot",
            },
        ),
    )


def _layouts() -> list[dict[str, object]]:
    return [
        _descriptor(
            "initial_state",
            24,
            [
                _segment("state.value", "float32", [2], 0, 8),
                _segment("system.episode_index", "uint64", [2], 8, 16),
            ],
        ),
        _descriptor(
            "step_action",
            12,
            [
                _segment("cmd.force", "float32", [2], 0, 8),
                _segment("step_decimation", "int32", [1], 8, 4),
            ],
        ),
        _descriptor(
            "step_result",
            20,
            [
                _segment("state.value", "float32", [2], 0, 8),
                _segment("system.state_valid", "uint8", [2], 8, 2),
                _segment("system.slot_fault_code", "uint16", [2], 16, 4),
            ],
        ),
        _descriptor("reset_request", 1, [_segment("system.reset_mask", "uint8", [1], 0, 1)]),
        _descriptor(
            "reset_result",
            32,
            [
                _segment("state.value", "float32", [2], 0, 8),
                _segment("system.reset_mask", "uint8", [1], 8, 1),
                _segment("system.episode_index", "uint64", [2], 16, 16),
            ],
        ),
    ]


def _robot_spec() -> RobotSpec:

    return RobotSpec(
        actuators=(),
        observations=(),
        reset=(),
        body_names=("root",),
        topology=RobotTopology(("root",), ("simulated",), 0, False, ()),
    )


def _initialize_payload() -> bytes:
    payload = bytearray(24)
    payload[0:8] = np.asarray([1.0, 2.0], dtype="<f4").tobytes()
    payload[8:24] = np.asarray([0, 0], dtype="<u8").tobytes()
    return bytes(payload)


def _step_payload() -> bytes:
    payload = bytearray(20)
    payload[0:8] = np.asarray([3.0, 4.0], dtype="<f4").tobytes()
    payload[8:10] = np.asarray([1, 0], dtype="u1").tobytes()
    payload[16:20] = np.asarray([0, 6], dtype="<u2").tobytes()
    return bytes(payload)


def _reset_payload() -> bytes:
    payload = bytearray(32)
    payload[0:8] = np.asarray([0.1, 0.2], dtype="<f4").tobytes()
    payload[8] = 1
    payload[16:32] = np.asarray([1, 0], dtype="<u8").tobytes()
    return bytes(payload)


class _RawSession:
    def __init__(self) -> None:
        self.config: Any = SimpleNamespace(
            worker=SimpleNamespace(slot_count=2, terrain_config={}, environment_id="test")
        )
        self.config.worker.decimation = (1, 1)
        self.input_requirements: tuple[Any, ...] = ()
        self.events: list[str] = []
        self.close_calls = 0
        self.step_payload: bytes | None = None
        self.reset_payload: bytes | None = None
        self.last_step_timing = {
            "client_request_validate": 0.001,
            "client_socket_send": 0.002,
            "client_response_wait_recv": 0.003,
            "client_response_validate": 0.004,
        }
        self.last_reset_timing = self.last_step_timing
        self.described_robot_spec = _robot_spec()
        self.descriptor: dict[str, Any] = {
            "phase": "describe",
            "topology": {},
            "available_state_schema": [],
            "available_action_schema": [],
        }

    def describe(self, schema_request: Mapping[str, Any]) -> InitializeDescription:

        self.events.append("describe")
        return InitializeDescription(self.descriptor)

    def initialize(self, schema_request: Mapping[str, Any]) -> InitializeResult:

        self.events.append("initialize")
        return InitializeResult(
            {
                "phase": "commit",
                "effective_worker_config": {"num_slots": 2},
                "layouts": _layouts(),
            },
            FrameHeader(2, 0, 3, 2, 24, 1, UUID(int=1), 1),
            _initialize_payload(),
        )

    def acknowledge_ready(self) -> Mapping[str, Any]:

        self.events.append("ready")
        return {}

    def event(self, request: Mapping[str, Any]) -> dict[str, Any]:

        self.events.append("event")
        return {}

    def step(self, layout_id: int, payload: bytes) -> tuple[object, bytes]:

        self.events.append("step")
        self.step_payload = payload
        return object(), _step_payload()

    def reset(self, layout_id: int, payload: bytes) -> tuple[object, bytes]:

        self.events.append("reset")
        self.reset_payload = payload
        return object(), _reset_payload()

    def close(self, reason: str = "session_close") -> None:

        self.close_calls += 1
        self.events.append("close")


def _initialize(adapter: UEWorkerSession) -> InitialState:

    return adapter.initialize_with_robot_spec(_schema(), lambda _robot_spec, _shapes: _schema())


def test_adapter_encodes_commands_and_decodes_state_batches() -> None:

    raw = _RawSession()
    adapter = UEWorkerSession(raw)
    initial = _initialize(adapter)
    adapter.acknowledge_ready()

    assert torch.equal(initial["state.value"], torch.tensor([1.0, 2.0]))
    assert torch.equal(initial.episode_index, torch.tensor([0, 0], dtype=torch.uint64))

    transition = adapter.step(PhysicalCommandBatch({"cmd.force": torch.tensor([7.0, 8.0])}))

    assert raw.step_payload == np.asarray([7.0, 8.0], dtype="<f4").tobytes() + np.asarray([1], dtype="<i4").tobytes()
    assert torch.equal(transition["state.value"], torch.tensor([3.0, 4.0]))
    assert torch.equal(transition.state_valid, torch.tensor([True, False]))
    assert torch.equal(transition.slot_fault_code, torch.tensor([0, 6], dtype=torch.uint16))
    assert set(adapter.last_step_timing) == {
        "client_action_encode",
        "client_request_validate",
        "client_socket_send",
        "client_response_wait_recv",
        "client_response_validate",
        "client_state_decode",
    }


def test_adapter_requires_and_encodes_variable_step_decimation() -> None:

    raw = _RawSession()
    raw.config.worker.decimation = (1, 7)
    adapter = UEWorkerSession(raw)
    _initialize(adapter)
    with pytest.raises(SessionError, match="step_decimation"):
        adapter.step(PhysicalCommandBatch({"cmd.force": torch.tensor([7.0, 8.0])}))
    adapter.step(PhysicalCommandBatch({"cmd.force": torch.tensor([7.0, 8.0])}), 7)
    assert raw.step_payload is not None
    assert raw.step_payload[-4:] == np.asarray([7], dtype="<i4").tobytes()


def test_adapter_packs_sparse_reset_and_updates_episode_index() -> None:

    raw = _RawSession()
    adapter = UEWorkerSession(raw)
    _initialize(adapter)
    post_reset = adapter.reset(torch.tensor([True, False]))

    assert raw.reset_payload == b"\x01"
    assert torch.equal(post_reset["state.value"], torch.tensor([0.1, 0.2]))
    assert torch.equal(post_reset.state_valid, torch.tensor([True, False]))
    assert torch.equal(post_reset.episode_index, torch.tensor([1, 0], dtype=torch.uint64))
    assert set(adapter.last_reset_timing) == {
        "client_reset_encode",
        "client_request_validate",
        "client_socket_send",
        "client_response_wait_recv",
        "client_response_validate",
        "client_reset_decode",
        "client_reset_roundtrip",
    }


def test_adapter_encodes_terrain_levels_at_the_negotiated_offset() -> None:

    class TerrainSession(_RawSession):
        def __init__(self) -> None:
            super().__init__()
            self.config.worker.terrain_config = {"num_levels": 3}

        def initialize(self, schema_request: Mapping[str, Any]) -> InitializeResult:
            result = super().initialize(schema_request)
            layouts = list(result.response["layouts"])
            request = next(item for item in layouts if item["layout_kind"] == "reset_request")
            request["payload_length"] = 12
            request["segments"] = [
                _segment("system.reset_mask", "uint8", [1], 0, 1),
                _segment("terrain_level", "uint16", [2], 8, 4),
            ]
            return InitializeResult(
                {**result.response, "layouts": layouts},
                result.initial_header,
                result.initial_payload,
            )

    raw = TerrainSession()
    adapter = UEWorkerSession(raw)
    _initialize(adapter)
    adapter.reset(
        torch.tensor([True, False]),
        torch.tensor([2, 1], dtype=torch.uint16),
    )

    assert raw.reset_payload == b"\x01\x00\x00\x00\x00\x00\x00\x00\x02\x00\x01\x00"
    with pytest.raises(SessionError, match="outside the configured range"):
        adapter.reset(torch.tensor([True, False]), torch.tensor([3, 1], dtype=torch.uint16))


def test_adapter_rejects_missing_required_system_segment() -> None:

    class MissingFaultSession(_RawSession):
        def initialize(self, schema_request: Mapping[str, Any]) -> InitializeResult:

            result = super().initialize(schema_request)
            layouts = list(result.response["layouts"])
            step_result = next(item for item in layouts if item["layout_kind"] == "step_result")
            step_result["segments"] = [
                segment for segment in step_result["segments"] if segment["name"] != "system.slot_fault_code"
            ]
            response = {**result.response, "layouts": layouts}
            return InitializeResult(response, result.initial_header, result.initial_payload)

    with pytest.raises(SessionError, match=r"system\.slot_fault_code"):
        _initialize(UEWorkerSession(MissingFaultSession()))


def test_adapter_rejects_reset_result_mask_mismatch() -> None:

    class MismatchedResetSession(_RawSession):
        def reset(self, layout_id: int, payload: bytes) -> tuple[object, bytes]:

            result = bytearray(_reset_payload())
            result[8] = 0
            return object(), bytes(result)

    raw = MismatchedResetSession()
    adapter = UEWorkerSession(raw)
    _initialize(adapter)
    with pytest.raises(SessionError, match="mask"):
        adapter.reset(torch.tensor([True, False]))
    adapter.close()
    assert raw.close_calls == 1
    assert raw.events[-1] == "close"


def test_adapter_rejects_unused_reset_mask_bits() -> None:

    class InvalidResetSession(_RawSession):
        def reset(self, layout_id: int, payload: bytes) -> tuple[object, bytes]:

            result = bytearray(_reset_payload())
            result[8] = 4
            return object(), bytes(result)

    raw = InvalidResetSession()
    adapter = UEWorkerSession(raw)
    _initialize(adapter)
    with pytest.raises(SessionError, match="unused"):
        adapter.reset(torch.tensor([True, False]))
    assert raw.close_calls == 1


@pytest.mark.parametrize("mask", [torch.tensor([True]), torch.tensor([[True], [False]])])
def test_adapter_rejects_wrong_reset_mask_shape_before_worker_mutation(mask: torch.Tensor) -> None:

    raw = _RawSession()
    adapter = UEWorkerSession(raw)
    _initialize(adapter)

    with pytest.raises(SessionError):
        adapter.reset(mask)

    assert raw.reset_payload is None
    assert raw.close_calls == 0


class _AtlasSession(_RawSession):
    def __init__(self) -> None:
        super().__init__()
        self.config.worker.environment_id = "uerl.environment.authored_terrain_atlas"
        self.config.worker.inputs = ()
        self.config.worker.environment_config = {
            "atlas.rows": 10.0,
            "atlas.columns": 20.0,
            "atlas.slot.0": 0.0,
            "atlas.slot.1": 41.0,
        }
        self.initial = np.array([[0, 0, -3600, 7600, 22], [2, 1, -2000, 6800, 26]], dtype="<f4")
        self.after = self.initial.copy()
        self.after[0] = [3, 0, -1200, 7600, 40]

    def initialize(self, schema_request: Mapping[str, Any]) -> InitializeResult:
        result = super().initialize(schema_request)
        for layout in result.response["layouts"]:
            kind = layout["layout_kind"]
            if kind in {"initial_state", "reset_result"}:
                layout["segments"].append(
                    _segment("system.atlas_placement", "float32", [2, 5], layout["payload_length"], 40)
                )
                layout["payload_length"] += 40
            if kind == "reset_request":
                layout["segments"].append(_segment("terrain_level", "uint16", [2], 8, 4))
                layout["payload_length"] = 12
        return InitializeResult(
            result.response,
            FrameHeader(2, 0, 3, 2, 64, 1, UUID(int=1), 1),
            _initialize_payload() + self.initial.tobytes(),
        )

    def reset(self, layout_id: int, payload: bytes) -> tuple[object, bytes]:
        self.reset_payload = payload
        return object(), _reset_payload() + self.after.tobytes()


def test_atlas_ignores_unselected_level_and_preserves_acknowledged_tile() -> None:
    raw = _AtlasSession()
    session = UEWorkerSession(raw)
    _initialize(session)
    session.reset(torch.tensor([True, False]), torch.tensor([3, 7]))
    assert session.atlas_placements is not None
    assert session.atlas_placements.tolist() == raw.after.tolist()
    assert session._terrain_levels.tolist() == [3, 2]


@pytest.mark.parametrize(("row", "column"), [(0, 0), (0, 1), (1, 0), (1, 3)])
def test_atlas_rejects_inconsistent_publication(row: int, column: int) -> None:
    raw = _AtlasSession()
    session = UEWorkerSession(raw)
    _initialize(session)
    raw.after[row, column] += 1
    with pytest.raises(SessionError, match="atlas"):
        session.reset(torch.tensor([True, False]), torch.tensor([3, 7]))
    assert session._terrain_levels.tolist() == [0, 2]
    assert raw.close_calls == 1


def test_atlas_rejects_invalid_level_before_submit() -> None:
    raw = _AtlasSession()
    session = UEWorkerSession(raw)
    _initialize(session)
    with pytest.raises(SessionError, match="configured range"):
        session.reset(torch.tensor([True, True]), torch.tensor([3, 10]))
    assert raw.reset_payload is None
    assert session._terrain_levels.tolist() == [0, 2]


def test_atlas_shards_keep_the_global_column_assignment() -> None:
    from dataclasses import replace

    from kinegen.core.config import WorkerConfig
    from kinegen.core.config.atlas import ATLAS_ID, AtlasRoutes

    worker = WorkerConfig(
        slot_count=5,
        environment_id=ATLAS_ID,
        environment_config={"atlas.rows": 10.0, "atlas.columns": 3.0, "atlas_column": -1.0},
    )
    routes = AtlasRoutes.from_worker(worker)
    assert routes is not None
    assert routes.columns == (0, 0, 1, 1, 2)
    shard = replace(worker, slot_count=2, environment_config=routes.scalars(worker, 3, 5))
    local = AtlasRoutes.from_worker(shard)
    assert local is not None and local.columns == (1, 2)
    assert "atlas_column" not in shard.environment_config
    assert shard.environment_config["atlas.slot.0"] == 1.0
    assert shard.environment_config["atlas.slot.1"] == 2.0
