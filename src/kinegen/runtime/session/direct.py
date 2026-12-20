"""Adapt the raw Session boundary to the typed DirectSession seam."""

from __future__ import annotations

import math
import struct
import time
from collections.abc import Callable, Mapping
from typing import Any, Protocol, cast, runtime_checkable

import numpy as np
import torch

from ...core.codec import InitializeDescription, InitializeResult, Layout
from ...core.config import ResolvedRunConfig
from ...core.config.atlas import AtlasRoutes
from ...core.config.manifest import RunRecorder
from ...core.config.robot import RobotSpec
from ...core.direct.robot_observation import ObservationShapeTable
from ...core.direct.types import InitialState, PhysicalCommandBatch, PostResetState, SessionSchema, TransitionState
from ...core.inputs import ResolvedInput
from ...core.mdp.lib.events import EventEffect, sample_robot_reset_distributions
from ...errors import SessionError
from .process import WorkerProcessController
from .transfer import (
    NUMPY_DTYPES,
    FieldPlan,
    compile_transfer_plans,
    encode_reset_mask,
    require_segment,
    trusted_layout,
    unpack_reset_mask,
    validate_layout_contract,
)
from .worker import BridgeFactory, KineGenSession


class _RawSession(Protocol):
    config: ResolvedRunConfig

    @property
    def described_robot_spec(self) -> RobotSpec | None: ...

    @property
    def last_step_timing(self) -> Mapping[str, float]: ...

    @property
    def last_reset_timing(self) -> Mapping[str, float]: ...

    def initialize(self, schema_request: Mapping[str, Any]) -> InitializeResult: ...

    def describe(self, schema_request: Mapping[str, Any]) -> InitializeDescription: ...

    @property
    def descriptor(self) -> Mapping[str, Any]: ...

    @property
    def input_requirements(self) -> tuple[ResolvedInput, ...]: ...

    def acknowledge_ready(self) -> Mapping[str, Any]: ...

    def step(self, layout_id: int, payload: bytes) -> tuple[Any, bytes]: ...

    def reset(self, layout_id: int, payload: bytes) -> tuple[Any, bytes]: ...

    def event(self, request: Mapping[str, Any]) -> Mapping[str, Any]: ...

    def close(self, reason: str = "session_close") -> None: ...


@runtime_checkable
class _AbortableSession(Protocol):
    def abort(self, reason: str = "aborted") -> None: ...


_EVENT_EFFECT_WIDTHS: dict[str, int] = {
    "ground_friction": 2,
    "terrain_tier_params": 1,
    "root_push": 3,
}


class UEWorkerSession:
    """Layer-1 single-Worker DirectSession owning process, Bridge, Manifest, and tensor codec."""

    owns_fresh_batches: bool = True

    @classmethod
    def open(
        cls,
        config: ResolvedRunConfig,
        *,
        device: str | torch.device = "cpu",
        process_controller: WorkerProcessController | None = None,
        bridge_factory: BridgeFactory | None = None,
        recorder: RunRecorder | None = None,
    ) -> UEWorkerSession:
        raw_session = KineGenSession.open(
            config,
            process_controller=process_controller or WorkerProcessController(),
            bridge_factory=bridge_factory,
            recorder=recorder,
        )
        return cls(raw_session, device=device)

    def __init__(self, session: _RawSession, *, device: str | torch.device = "cpu") -> None:
        self._session = session
        self._device = torch.device(device)
        self.num_slots = session.config.worker.slot_count
        raw_decimation = session.config.worker.decimation
        self._decimation_range: tuple[int, int] | None = (
            (int(raw_decimation[0]), int(raw_decimation[1]))
            if isinstance(raw_decimation, tuple) and len(raw_decimation) == 2
            else None
        )
        self._layouts: dict[str, Layout] = {}
        self._schema: SessionSchema | None = None
        self._initial_state: InitialState | None = None
        self._initialize_result: InitializeResult | None = None
        self._robot_spec: RobotSpec | None = None
        self._terrain_config = session.config.worker.terrain_config
        self._atlas = AtlasRoutes.from_worker(session.config.worker)
        self.atlas_placements: torch.Tensor | None = None
        self._terrain_enabled = bool(self._terrain_config) or self._atlas is not None
        self._terrain_levels = torch.tensor(
            self._atlas.initial if self._atlas else (0,) * self.num_slots, dtype=torch.uint16, device=self._device
        )
        self._episode_index = torch.zeros(self.num_slots, dtype=torch.uint64, device=self._device)
        self._closed = False
        self._last_step_timing: dict[str, float] = {}
        self._last_reset_timing: dict[str, float] = {}
        self._state_decode_plans: dict[str, tuple[FieldPlan, ...]] = {}
        self._meta_decode_plans: dict[str, dict[str, FieldPlan]] = {}
        self._step_encode_plan: tuple[FieldPlan, ...] = ()
        self._step_encode_buffer = bytearray()
        self._all_valid = torch.ones(self.num_slots, dtype=torch.bool, device=self._device)
        self._zero_faults = torch.zeros(self.num_slots, dtype=torch.uint16, device=self._device)

    @property
    def initial_state(self) -> InitialState:
        if self._initial_state is None:
            raise SessionError("initial state is unavailable before Initialize")
        return self._initial_state

    @property
    def last_step_timing(self) -> Mapping[str, float]:
        return self._last_step_timing

    @property
    def last_reset_timing(self) -> Mapping[str, float]:
        return self._last_reset_timing

    @property
    def descriptor(self) -> Mapping[str, Any]:
        return self._session.descriptor

    @property
    def last_initialize_result(self) -> InitializeResult | None:
        return self._initialize_result

    @property
    def input_requirements(self) -> tuple[ResolvedInput, ...]:
        return self._session.input_requirements

    def describe_topology(
        self,
        schema: SessionSchema,
    ) -> tuple[InitializeDescription, RobotSpec, ObservationShapeTable]:
        description = self._session.describe(schema.as_request())
        robot_spec = self._session.described_robot_spec
        if robot_spec is None:
            raise SessionError("Worker description did not produce a RobotSpec")
        observation_shapes = ObservationShapeTable.from_descriptor(description.response)
        return description, robot_spec, observation_shapes

    def commit_initialize(
        self,
        bound_schema: SessionSchema,
        robot_spec: RobotSpec | None = None,
    ) -> InitialState:
        self._robot_spec = robot_spec
        result = self._session.initialize(bound_schema.as_request())
        self._initialize_result = result
        return self._finish_initialize(bound_schema, result)

    def initialize_with_robot_spec(
        self,
        schema: SessionSchema,
        bind_robot_spec: Callable[[RobotSpec, ObservationShapeTable], SessionSchema],
    ) -> InitialState:
        _description, robot_spec, observation_shapes = self.describe_topology(schema)
        bound_schema = bind_robot_spec(robot_spec, observation_shapes)
        return self.commit_initialize(bound_schema, robot_spec)

    def _finish_initialize(self, schema: SessionSchema, result: InitializeResult) -> InitialState:
        self._schema = schema
        response = result.response
        self._layouts = {descriptor["layout_kind"]: trusted_layout(descriptor) for descriptor in response["layouts"]}
        validate_layout_contract(
            layouts=self._layouts,
            schema=schema,
            num_slots=self.num_slots,
            terrain_enabled=self._terrain_enabled,
            robot_spec=self._robot_spec,
        )
        plans = compile_transfer_plans(self._layouts, schema)
        self._state_decode_plans = plans.state_decode
        self._meta_decode_plans = plans.meta_decode
        self._step_encode_plan = plans.step_encode
        self._step_encode_buffer = bytearray(plans.step_encode_payload_length)
        values, state_valid, fault_code, episode_index = self._decode_state(
            "initial_state",
            result.initial_payload,
        )
        if self._atlas:
            self._accept_placements("initial_state", result.initial_payload, self._terrain_levels, episode_index)
        self._episode_index = episode_index
        self._initial_state = InitialState(values, state_valid, fault_code, episode_index)
        return self._initial_state

    def acknowledge_ready(self) -> None:
        self._session.acknowledge_ready()

    def step(self, command: PhysicalCommandBatch, step_decimation: int | None = None) -> TransitionState:
        layout = self._layouts["step_action"]
        decimation_range = self._decimation_range
        if decimation_range is None:
            raise SessionError("step_decimation is missing or outside the configured range")
        if step_decimation is None and decimation_range[0] == decimation_range[1]:
            step_decimation = decimation_range[0]
        if (
            type(step_decimation) is not int
            or step_decimation < decimation_range[0]
            or step_decimation > decimation_range[1]
        ):
            raise SessionError("step_decimation is missing or outside the configured range")
        encode_start = time.perf_counter()
        encoded = self._encode_commands(command, step_decimation)
        action_encode_s = time.perf_counter() - encode_start
        _header, payload = self._session.step(layout.layout_id, encoded)
        decode_start = time.perf_counter()
        values, state_valid, fault_code, _episode_index = self._decode_state(
            "step_result",
            payload,
        )
        state_decode_s = time.perf_counter() - decode_start
        self._last_step_timing = {
            "client_action_encode": action_encode_s,
            **self._session.last_step_timing,
            "client_state_decode": state_decode_s,
        }
        return TransitionState(values, state_valid, fault_code, self._episode_index.clone())

    def apply_event(self, effect: EventEffect) -> Mapping[str, Any]:
        mask = effect.mask.detach().to(device="cpu", dtype=torch.bool).reshape(-1)
        if mask.numel() != self.num_slots:
            raise SessionError("event mask must contain one value per Slot")
        values = effect.values.detach().to(device="cpu", dtype=torch.float32)
        if values.ndim != 2 or values.shape[0] != self.num_slots:
            raise SessionError("event values must be a full-batch matrix")
        if not bool(torch.isfinite(values).all()):
            raise SessionError("event values must be finite")
        expected_width = _EVENT_EFFECT_WIDTHS.get(effect.kind)
        if expected_width is None or values.shape[1] != expected_width:
            raise SessionError(f"event {effect.kind!r} has an unsupported value shape")
        selected = torch.nonzero(mask, as_tuple=False).flatten()
        response = self._session.event(
            {
                "kind": effect.kind,
                "slot_ids": selected.tolist(),
                "values": values[selected].tolist(),
            }
        )
        if response.get("applied") is not True or response.get("kind") != effect.kind:
            raise SessionError(f"Worker rejected event {effect.kind!r}")
        return response

    def reset(
        self,
        reset_mask: torch.Tensor,
        terrain_levels: torch.Tensor | None = None,
        reset_values: torch.Tensor | None = None,
    ) -> PostResetState:
        if reset_mask.shape != (self.num_slots,):
            raise SessionError("reset mask must be a vector with one value per Slot")
        reset_start = time.perf_counter()
        layout = self._layouts["reset_request"]
        encoded_levels = self._terrain_levels if terrain_levels is None else terrain_levels
        encode_start = time.perf_counter()
        encoded_reset_values = self._sample_reset_values(reset_mask) if reset_values is None else reset_values
        payload = self._encode_reset_request(layout, reset_mask, encoded_levels, encoded_reset_values)
        reset_encode_s = time.perf_counter() - encode_start
        _header, payload = self._session.reset(layout.layout_id, payload)
        decode_start = time.perf_counter()
        try:
            values, _state_valid, _fault_code, episode_index, response_mask = self._decode_reset_payload(payload)
        except SessionError:
            self.close("direct_session_reset_mask_invalid")
            raise
        request_mask = reset_mask.to(device=self._device, dtype=torch.bool)
        if not torch.equal(response_mask, request_mask):
            self.close("direct_session_reset_mask_mismatch")
            raise SessionError("Worker ResetResult mask does not match the request mask")
        if self._terrain_enabled:
            expected = torch.where(
                request_mask,
                encoded_levels.to(device=self._device, dtype=torch.int64).reshape(-1),
                self._terrain_levels.long(),
            )
            if self._atlas:
                self._accept_placements("reset_result", payload, expected, episode_index, request_mask)
            self._terrain_levels = expected.to(dtype=torch.uint16)
        self._episode_index = episode_index
        reset_decode_s = time.perf_counter() - decode_start
        self._last_reset_timing = {
            "client_reset_encode": reset_encode_s,
            **self._session.last_reset_timing,
            "client_reset_decode": reset_decode_s,
            "client_reset_roundtrip": time.perf_counter() - reset_start,
        }
        return PostResetState(
            values,
            response_mask,
            torch.zeros_like(episode_index, dtype=torch.uint16),
            episode_index,
        )

    def close(self, reason: str = "session_close") -> None:
        if self._closed:
            return
        self._closed = True
        self._session.close(reason)

    def abort(self, reason: str = "aborted") -> None:
        if self._closed:
            return
        self._closed = True
        if isinstance(self._session, _AbortableSession):
            self._session.abort(reason)
        else:
            self._session.close(reason)

    def _decode_state(
        self,
        layout_kind: str,
        payload: bytes,
    ) -> tuple[dict[str, torch.Tensor], torch.Tensor, torch.Tensor, torch.Tensor]:
        values, state_valid, fault_code, episode_index, _wire = self._decode_state_from_plan(layout_kind, payload)
        return values, state_valid, fault_code, episode_index

    def _decode_reset_payload(
        self,
        payload: bytes,
    ) -> tuple[dict[str, torch.Tensor], torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor]:
        values, state_valid, fault_code, episode_index, wire = self._decode_state_from_plan("reset_result", payload)
        mask_plan = self._meta_decode_plans["reset_result"]["system.reset_mask"]
        raw = np.ndarray(mask_plan.shape, dtype=mask_plan.dtype, buffer=wire, offset=mask_plan.offset)
        response_mask = unpack_reset_mask(raw, num_slots=self.num_slots, device=self._device)
        return values, state_valid, fault_code, episode_index, response_mask

    def _decode_state_from_plan(
        self,
        layout_kind: str,
        payload: bytes,
    ) -> tuple[dict[str, torch.Tensor], torch.Tensor, torch.Tensor, torch.Tensor, np.ndarray[Any, Any]]:
        wire = np.frombuffer(payload, dtype=np.uint8).copy()
        device = self._device
        on_cpu = device.type == "cpu"
        state_plan = self._state_decode_plans[layout_kind]
        values = {
            plan.name: (
                torch.from_numpy(np.ndarray(plan.shape, dtype=plan.dtype, buffer=wire, offset=plan.offset))
                if on_cpu
                else torch.from_numpy(np.ndarray(plan.shape, dtype=plan.dtype, buffer=wire, offset=plan.offset)).to(
                    device=device
                )
            )
            for plan in state_plan
        }
        meta = self._meta_decode_plans[layout_kind]
        if layout_kind == "step_result":
            sv_plan = meta["system.state_valid"]
            sv_tensor = torch.from_numpy(
                np.ndarray(sv_plan.shape, dtype=sv_plan.dtype, buffer=wire, offset=sv_plan.offset)
            ).bool()
            state_valid = sv_tensor if on_cpu else sv_tensor.to(device=device)
            fc_plan = meta["system.slot_fault_code"]
            fc_tensor = torch.from_numpy(
                np.ndarray(fc_plan.shape, dtype=fc_plan.dtype, buffer=wire, offset=fc_plan.offset)
            )
            fault_code = fc_tensor if on_cpu else fc_tensor.to(device=device)
        else:
            state_valid = self._all_valid
            fault_code = self._zero_faults
        if layout_kind in {"initial_state", "reset_result"}:
            ep_plan = meta["system.episode_index"]
            ep_tensor = torch.from_numpy(
                np.ndarray(ep_plan.shape, dtype=ep_plan.dtype, buffer=wire, offset=ep_plan.offset)
            )
            episode_index = ep_tensor if on_cpu else ep_tensor.to(device=device)
        else:
            episode_index = self._episode_index.clone()
        return values, state_valid, fault_code, episode_index, wire

    def _encode_commands(self, command: PhysicalCommandBatch, step_decimation: int) -> bytes:
        buf = self._step_encode_buffer
        buf_view = memoryview(buf)
        for plan in self._step_encode_plan:
            if plan.name == "step_decimation":
                struct.pack_into("<i", buf, plan.offset, step_decimation)
                continue
            tensor = command[plan.name].detach()
            if tensor.device.type != "cpu" or tensor.dtype != torch.float32:
                tensor = tensor.to(device="cpu", dtype=torch.float32)
            if not tensor.is_contiguous():
                tensor = tensor.contiguous()
            arr = tensor.numpy().reshape(plan.shape)
            if arr.dtype != plan.dtype:
                arr = np.asarray(arr, dtype=plan.dtype)
            buf_view[plan.offset : plan.offset + plan.byte_length] = memoryview(cast(Any, arr)).cast("B")
        return bytes(buf)

    def _encode_reset_request(
        self,
        layout: Layout,
        reset_mask: torch.Tensor,
        terrain_levels: torch.Tensor,
        reset_values: torch.Tensor | None,
    ) -> bytes:
        payload = bytearray(encode_reset_mask(layout, reset_mask))
        terrain_segment = next((item for item in layout.segments if item.name == "terrain_level"), None)
        if terrain_segment is None:
            if self._terrain_enabled:
                raise SessionError("reset_request layout is missing terrain_level")
        else:
            if terrain_segment.dtype != "uint16" or terrain_segment.shape != (self.num_slots,):
                raise SessionError("reset_request terrain_level segment does not match the Slot batch")
            if terrain_levels.dtype == torch.bool or terrain_levels.is_floating_point() or terrain_levels.is_complex():
                raise SessionError("terrain levels must use an integer tensor")
            levels = terrain_levels.detach().to(device="cpu", dtype=torch.int64).reshape(-1)
            if levels.numel() != self.num_slots:
                raise SessionError("terrain levels must contain one value per Slot")
            if self._terrain_enabled:
                raw_num_levels = self._atlas.rows if self._atlas else self._terrain_config["num_levels"]
                assert isinstance(raw_num_levels, int)
                num_levels = raw_num_levels
                if bool(torch.any(levels < 0)) or bool(torch.any(levels >= num_levels)):
                    raise SessionError("terrain levels are outside the configured range")
            raw = np.asarray(levels.tolist(), dtype=NUMPY_DTYPES["uint16"]).tobytes(order="C")
            payload[terrain_segment.offset : terrain_segment.offset + terrain_segment.byte_length] = raw
        reset_segment = next((item for item in layout.segments if item.name == "robot.reset.values"), None)
        if reset_segment is not None:
            if reset_values is None:
                raise SessionError("reset_request layout requires Robot reset values")
            values = reset_values.detach().to(device="cpu", dtype=torch.float32).reshape(-1)
            if values.numel() != math.prod(reset_segment.shape) or not bool(torch.isfinite(values).all()):
                raise SessionError("Robot reset values do not match the negotiated layout")
            raw_values = np.asarray(values.numpy(), dtype=NUMPY_DTYPES["float32"]).tobytes(order="C")
            payload[reset_segment.offset : reset_segment.offset + reset_segment.byte_length] = raw_values
        elif reset_values is not None:
            raise SessionError("Robot reset values were supplied without a negotiated segment")
        return bytes(payload)

    def _accept_placements(
        self,
        kind: str,
        payload: bytes,
        expected_levels: torch.Tensor,
        episodes: torch.Tensor,
        mask: torch.Tensor | None = None,
    ) -> None:
        assert self._atlas is not None
        try:
            seg = require_segment(self._layouts[kind], "system.atlas_placement", "float32", (self.num_slots, 5))
            rows = torch.from_numpy(np.ndarray(seg.shape, dtype="<f4", buffer=payload, offset=seg.offset).copy())
            expected_episodes = self._episode_index.long()
            if mask is not None:
                expected_episodes = expected_episodes + mask.long()
                previous = self.atlas_placements
                if previous is None or not torch.equal(rows[~mask.cpu()], previous[~mask.cpu()]):
                    raise SessionError("Worker moved an unselected atlas slot")
            if (
                not torch.isfinite(rows).all()
                or not torch.equal(rows[:, 0], expected_levels.cpu().float())
                or not torch.equal(rows[:, 1], torch.tensor(self._atlas.columns, dtype=torch.float32))
                or not torch.equal(episodes.long(), expected_episodes)
            ):
                raise SessionError("Worker atlas placement or episode acknowledgement mismatch")
        except (SessionError, ValueError, TypeError):
            self.close("invalid_atlas_acknowledgement")
            raise
        self.atlas_placements = rows

    def _sample_reset_values(self, reset_mask: torch.Tensor) -> torch.Tensor | None:
        if self._robot_spec is None or not self._robot_spec.reset:
            return None
        semantics = self._session.config.worker.robot_semantics
        if semantics is None:
            raise SessionError("RobotSpec reset bindings have no RobotConfig owner")
        return sample_robot_reset_distributions(
            robot_spec=self._robot_spec,
            robot_semantics=semantics,
            run_seed=self._session.config.worker.run_seed,
            episode_index=self._episode_index,
            reset_mask=reset_mask,
        )


__all__ = ["UEWorkerSession"]
