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
    trusted_layout,
    unpack_reset_mask,
    validate_layout_contract,
)
from .worker import BridgeFactory, UERLSession


class _RawSession(Protocol):
    """Define the small raw Session surface required by the adapter."""

    config: ResolvedRunConfig

    @property
    def described_robot_spec(self) -> RobotSpec | None:
        """Return the RobotSpec produced by the required Describe phase."""

        ...

    @property
    def last_step_timing(self) -> Mapping[str, float]:
        """Return exclusive timings for the latest raw Step exchange."""

        ...

    @property
    def last_reset_timing(self) -> Mapping[str, float]:
        """Return exclusive timings for the latest raw Reset exchange."""

        ...

    def initialize(self, schema_request: Mapping[str, Any]) -> InitializeResult:
        """Run the Session Initialize transaction."""

        ...

    def describe(self, schema_request: Mapping[str, Any]) -> InitializeDescription:
        """Run the required topology description phase."""

        ...

    @property
    def descriptor(self) -> Mapping[str, Any]:
        """Return the last UE Initialize description DTO."""

        ...

    @property
    def input_requirements(self) -> tuple[ResolvedInput, ...]:
        """Return the effective input contract accepted by this initialized Worker."""

        ...

    def acknowledge_ready(self) -> Mapping[str, Any]:
        """Pass the persisted Manifest hash to the Worker."""

        ...

    def step(self, layout_id: int, payload: bytes) -> tuple[Any, bytes]:
        """Exchange one raw Step frame."""

        ...

    def reset(self, layout_id: int, payload: bytes) -> tuple[Any, bytes]:
        """Exchange one raw Reset frame."""

        ...

    def event(self, request: Mapping[str, Any]) -> Mapping[str, Any]:
        """Exchange one raw event request while the Worker is Ready."""

        ...

    def close(self, reason: str = "session_close") -> None:
        """Close the raw Session."""

        ...


@runtime_checkable
class _AbortableSession(Protocol):
    """Optional immediate-abort capability for raw sessions."""

    def abort(self, reason: str = "aborted") -> None: ...


# Wire matrix widths required by the UE SocketBridge event handler for each EventEffect kind.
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
        enable_perf_log: bool | None = None,
    ) -> UEWorkerSession:
        """Launch or attach one UE Worker and return a ready-to-initialize DirectSession."""

        raw_session = UERLSession.open(
            config,
            process_controller=process_controller or WorkerProcessController(),
            bridge_factory=bridge_factory,
            recorder=recorder,
            enable_perf_log=enable_perf_log,
        )
        return cls(raw_session, device=device)

    def __init__(self, session: _RawSession, *, device: str | torch.device = "cpu") -> None:
        """Bind this Worker session to an underlying transport/process session and Torch device."""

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
        self._terrain_enabled = bool(self._terrain_config)
        self._terrain_levels = torch.zeros(self.num_slots, dtype=torch.uint16, device=self._device)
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
        """Return the decoded Worker state before DirectEnv performs its first reset."""

        if self._initial_state is None:
            raise SessionError("initial state is unavailable before Initialize")
        return self._initial_state

    @property
    def last_step_timing(self) -> Mapping[str, float]:
        """Return exclusive client timings for the latest typed Step."""

        return self._last_step_timing

    @property
    def last_reset_timing(self) -> Mapping[str, float]:
        """Return exclusive client timings for the latest typed Reset."""

        return self._last_reset_timing

    @property
    def descriptor(self) -> Mapping[str, Any]:
        """Return the UE Initialize description used for shape negotiation."""

        return self._session.descriptor

    @property
    def last_initialize_result(self) -> InitializeResult | None:
        """Return the raw InitializeResult captured during commit, if any."""

        return self._initialize_result

    @property
    def input_requirements(self) -> tuple[ResolvedInput, ...]:
        """Return the effective input contract accepted by this initialized Worker."""

        return self._session.input_requirements

    def describe_topology(
        self,
        schema: SessionSchema,
    ) -> tuple[InitializeDescription, RobotSpec, ObservationShapeTable]:
        """Describe UE topology and observation shapes before committing schemas."""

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
        """Commit one bound Task schema and decode its initial batch."""

        self._robot_spec = robot_spec
        result = self._session.initialize(bound_schema.as_request())
        self._initialize_result = result
        return self._finish_initialize(bound_schema, result)

    def initialize_with_robot_spec(
        self,
        schema: SessionSchema,
        bind_robot_spec: Callable[[RobotSpec, ObservationShapeTable], SessionSchema],
    ) -> InitialState:
        """Describe topology, bind Task semantics, then commit one schema."""

        _description, robot_spec, observation_shapes = self.describe_topology(schema)
        bound_schema = bind_robot_spec(robot_spec, observation_shapes)
        return self.commit_initialize(bound_schema, robot_spec)

    def _finish_initialize(self, schema: SessionSchema, result: InitializeResult) -> InitialState:
        """Cache the committed layouts and decode its initial batch."""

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
        self._episode_index = episode_index
        self._initial_state = InitialState(values, state_valid, fault_code, episode_index)
        return self._initial_state

    def acknowledge_ready(self) -> None:
        """Enter the Worker Ready state after the Manifest is persisted.

        Raises:
            SessionError: If the raw Session is not initialized or the Ready
                acknowledgement fails.

        Side effects:
            Forward the persisted Manifest identity through the raw Session.
            Call exactly once between ``initialize`` and ``step``/``reset``.
        """

        self._session.acknowledge_ready()

    def step(self, command: PhysicalCommandBatch, step_decimation: int | None = None) -> TransitionState:
        """Encode one named command batch and decode the Worker transition.

        Args:
            command: Full-batch named physical commands in the negotiated field
                names and stable Slot order.
            step_decimation: One positive int32 physics-frame count shared by
                all Slots. A fixed ``[N, N]`` configuration may omit it; a
                variable range must supply it explicitly.

        Returns:
            A TransitionState whose values, validity, and fault codes are copied
            from the Worker response. The episode-index vector remains the last
            known full-batch index until Reset returns updated indices.

        Raises:
            SessionError: If the command cannot satisfy the negotiated layout
                or the raw Session rejects the Step exchange.

        Side effects:
            Advance the Worker exactly once and replace no rows locally; the
            Direct environment decides whether and when to reset rows.
        """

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
        """Encode one typed event effect and forward it to the raw Session."""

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
        """Reset selected Slots and decode their Post-Reset State.

        Args:
            reset_mask: Boolean tensor with one element per Slot. The request is
                encoded as the negotiated little-endian bitset.
            terrain_levels: Optional full-batch terrain levels. Selected rows are
                placed on the requested pre-generated tiers.

        Returns:
            A full-batch PostResetState. Selected rows contain the new episode;
            unselected rows remain aligned with their existing episode.

        Raises:
            SessionError: If the response bitset contains unused bits or differs
                from the request mask.

        Side effects:
            Reset exactly the requested Worker rows, update the local episode
            indices, and close the raw Session on a reset-mask contract failure.
        """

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
        self._episode_index = episode_index
        if self._terrain_enabled:
            self._terrain_levels = encoded_levels.to(device=self._device, dtype=torch.uint16).reshape(-1).clone()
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
        """Close the underlying Session once.

        Args:
            reason: Audit text passed to raw Session cleanup.

        Side effects:
            Mark the adapter closed and release raw Session resources. Repeated
            calls are no-ops; no retry or reconnect is attempted.
        """

        if self._closed:
            return
        self._closed = True
        self._session.close(reason)

    def abort(self, reason: str = "aborted") -> None:
        """Immediately abort the underlying Session without graceful shutdown.

        Safe to call concurrently while another thread is blocked inside an
        in-flight Step/Reset exchange. Repeated calls are no-ops.
        """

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
        """Decode named state fields and protocol system vectors using a single payload copy."""

        values, state_valid, fault_code, episode_index, _wire = self._decode_state_from_plan(layout_kind, payload)
        return values, state_valid, fault_code, episode_index

    def _decode_reset_payload(
        self,
        payload: bytes,
    ) -> tuple[dict[str, torch.Tensor], torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor]:
        """Decode ResetResult state and reset mask from a single wire buffer copy."""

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
        """Slice all state tensors and metadata from one owned uint8 wire buffer copy."""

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
        """Encode each negotiated command segment in field-major layout order."""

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
        """Pack reset mask and the optional negotiated terrain-level segment."""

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
                raw_num_levels = self._terrain_config["num_levels"]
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

    def _sample_reset_values(self, reset_mask: torch.Tensor) -> torch.Tensor | None:
        """Sample Python-owned Robot reset targets into the fixed wire vector."""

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
