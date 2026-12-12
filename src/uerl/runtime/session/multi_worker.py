"""Parallel multi-worker DirectSession coordinator across independent UE processes."""

from __future__ import annotations

import socket
import time
from collections.abc import Callable, Mapping, Sequence
from concurrent.futures import FIRST_EXCEPTION, Future, ThreadPoolExecutor, wait
from contextlib import ExitStack
from dataclasses import dataclass, replace
from pathlib import Path
from typing import Any, Protocol, runtime_checkable

import torch

from ...core.codec import InitializeDescription, InitializeResult
from ...core.config import LaunchMode, PresentationMode, ResolvedRunConfig
from ...core.config.manifest import RunRecorder
from ...core.config.robot import RobotSpec
from ...core.direct.robot_observation import ObservationShapeTable
from ...core.direct.types import InitialState, PhysicalCommandBatch, PostResetState, SessionSchema, TransitionState
from ...core.mdp.lib.events import EventEffect
from ...errors import ConfigError, ProtocolError, SessionError
from .direct import UEWorkerSession
from .worker import _build_manifest


class _WorkerAdapter(Protocol):
    """Subset of UEWorkerSession required by MultiWorkerDirectSession."""

    num_slots: int

    @property
    def descriptor(self) -> Mapping[str, Any]: ...

    @property
    def input_requirements(self) -> object: ...

    @property
    def last_step_timing(self) -> Mapping[str, float]: ...

    @property
    def last_reset_timing(self) -> Mapping[str, float]: ...

    @property
    def last_initialize_result(self) -> InitializeResult | None: ...

    def describe_topology(
        self,
        schema: SessionSchema,
    ) -> tuple[InitializeDescription, RobotSpec, ObservationShapeTable]: ...

    def commit_initialize(
        self,
        bound_schema: SessionSchema,
        robot_spec: RobotSpec | None = None,
    ) -> InitialState: ...

    def acknowledge_ready(self) -> None: ...

    def step(self, command: PhysicalCommandBatch, step_decimation: int | None = None) -> TransitionState: ...

    def reset(
        self,
        reset_mask: torch.Tensor,
        terrain_levels: torch.Tensor | None = None,
        reset_values: torch.Tensor | None = None,
    ) -> PostResetState: ...

    def apply_event(self, effect: EventEffect) -> Mapping[str, Any]: ...

    def close(self, reason: str = "session_close") -> None: ...


@runtime_checkable
class _AbortableWorkerAdapter(Protocol):
    """Optional immediate-abort capability for worker adapters."""

    def abort(self, reason: str = "aborted") -> None: ...


@dataclass(frozen=True, slots=True)
class _WorkerSlice:
    index: int
    start: int
    end: int
    config: ResolvedRunConfig
    adapter: _WorkerAdapter


def partition_slot_ranges(total_slots: int, num_workers: int) -> list[tuple[int, int]]:
    """Split ``total_slots`` into ``num_workers`` contiguous non-empty slices."""

    if num_workers < 2:
        raise ConfigError(
            "MultiWorkerDirectSession requires num_workers >= 2",
            code="INVALID_NUM_WORKERS",
            path="runner.num_workers",
        )
    if num_workers > total_slots:
        raise ConfigError(
            f"num_workers ({num_workers}) cannot exceed slot_count ({total_slots})",
            code="INVALID_NUM_WORKERS",
            path="runner.num_workers",
        )
    base, rem = divmod(total_slots, num_workers)
    ranges: list[tuple[int, int]] = []
    offset = 0
    for idx in range(num_workers):
        width = base + (1 if idx < rem else 0)
        ranges.append((offset, offset + width))
        offset += width
    return ranges


def _allocate_distinct_ports(count: int) -> list[int]:
    """Bind ``count`` TCP sockets simultaneously so all assigned ports are distinct."""

    with ExitStack() as stack:
        sockets = [stack.enter_context(socket.socket(socket.AF_INET, socket.SOCK_STREAM)) for _ in range(count)]
        ports: list[int] = []
        for probe in sockets:
            probe.bind(("127.0.0.1", 0))
            ports.append(int(probe.getsockname()[1]))
        return ports


def _replace_port_arg(worker_args: tuple[str, ...], port: int) -> tuple[str, ...]:
    updated: list[str] = []
    replaced = False
    for arg in worker_args:
        if arg.startswith("-uerlport="):
            updated.append(f"-uerlport={port}")
            replaced = True
        else:
            updated.append(arg)
    if not replaced:
        updated.append(f"-uerlport={port}")
    return tuple(updated)


def _aggregate_max_timings(timings: Sequence[Mapping[str, float]]) -> dict[str, float]:
    merged: dict[str, float] = {}
    for entry in timings:
        for key, value in entry.items():
            prev = merged.get(key)
            if prev is None or value > prev:
                merged[key] = float(value)
    return merged


class MultiWorkerDirectSession:
    """Coordinate W independent UE Worker sessions behind one DirectSession seam."""

    owns_fresh_batches: bool = True

    def __init__(
        self,
        config: ResolvedRunConfig,
        workers: Sequence[_WorkerSlice],
        executor: ThreadPoolExecutor,
        *,
        device: str | torch.device = "cpu",
    ) -> None:
        self._config = config
        self._workers = list(workers)
        self._executor = executor
        self._device = torch.device(device)
        self.num_slots = config.worker.slot_count
        self._episode_index = torch.zeros(self.num_slots, dtype=torch.uint64, device=self._device)
        self._value_specs: dict[str, tuple[tuple[int, ...], torch.dtype]] = {}
        self._last_step_timing: dict[str, float] = {}
        self._last_reset_timing: dict[str, float] = {}
        self._closed = False
        self._failed = False

    @classmethod
    def open(
        cls,
        config: ResolvedRunConfig,
        *,
        num_workers: int,
        device: str | torch.device = "cpu",
        worker_factory: Callable[[ResolvedRunConfig, str | torch.device], _WorkerAdapter] | None = None,
        port_allocator: Callable[[int], list[int]] | None = None,
    ) -> MultiWorkerDirectSession:
        """Launch ``num_workers`` parallel UE Worker sessions on contiguous slot slices."""

        if config.session.mode is not LaunchMode.LAUNCH:
            raise ConfigError(
                "multi-worker training requires session.mode='launch'",
                code="UNSUPPORTED_MULTI_WORKER_MODE",
                path="session.mode",
            )
        if config.session.presentation_mode is not PresentationMode.NONE:
            raise ConfigError(
                "multi-worker training requires headless session.presentation_mode='none'",
                code="UNSUPPORTED_MULTI_WORKER_PRESENTATION",
                path="session.presentation_mode",
            )
        ranges = partition_slot_ranges(config.worker.slot_count, num_workers)
        ports = (port_allocator or _allocate_distinct_ports)(num_workers)
        if len(ports) != num_workers or len(set(ports)) != num_workers:
            raise ConfigError("multi-worker port allocator returned duplicate or incomplete ports")

        make_worker = worker_factory or (lambda cfg, dev: UEWorkerSession.open(cfg, device=dev))

        sub_configs: list[ResolvedRunConfig] = []
        base_dir = Path(config.logging.run_directory)
        for index, (start, end) in enumerate(ranges):
            port = ports[index]
            sub_configs.append(
                replace(
                    config,
                    session=replace(
                        config.session,
                        port=port,
                        worker_args=_replace_port_arg(config.session.worker_args, port),
                    ),
                    worker=replace(
                        config.worker,
                        slot_count=end - start,
                        run_seed=config.worker.run_seed + index,
                    ),
                    logging=replace(config.logging, run_directory=base_dir / f"worker_{index}"),
                )
            )

        executor = ThreadPoolExecutor(max_workers=num_workers, thread_name_prefix="uerl-worker")
        opened: list[_WorkerAdapter | None] = [None] * num_workers

        def _open_one(idx: int) -> _WorkerSlice:
            sub_cfg = sub_configs[idx]
            adapter = make_worker(sub_cfg, device)
            opened[idx] = adapter
            start, end = ranges[idx]
            return _WorkerSlice(idx, start, end, sub_cfg, adapter)

        futures: list[Future[_WorkerSlice]] = [executor.submit(_open_one, i) for i in range(num_workers)]
        wait(futures)
        first_error: BaseException | None = None
        workers: list[_WorkerSlice] = []
        for future in futures:
            exc = future.exception()
            if exc is not None:
                if first_error is None:
                    first_error = exc
            else:
                workers.append(future.result())

        if first_error is not None:
            for raw in opened:
                if raw is not None:
                    try:
                        raw.close("multi_worker_open_failed")
                    except Exception as close_exc:
                        first_error.add_note(f"worker cleanup failed: {close_exc}")
            executor.shutdown(wait=True)
            raise first_error

        workers.sort(key=lambda item: item.index)
        return cls(config, workers, executor, device=device)

    @property
    def descriptor(self) -> Mapping[str, Any]:
        """Return worker 0's UE Describe response used for shape negotiation."""

        return self._workers[0].adapter.descriptor

    @property
    def input_requirements(self) -> object:
        """Return the effective input contract negotiated on worker 0."""

        return self._workers[0].adapter.input_requirements

    @property
    def last_step_timing(self) -> Mapping[str, float]:
        """Return the critical-path (max-across-workers) Step timings."""

        return self._last_step_timing

    @property
    def last_reset_timing(self) -> Mapping[str, float]:
        """Return the critical-path (max-across-workers) Reset timings."""

        return self._last_reset_timing

    def initialize_with_robot_spec(
        self,
        schema: SessionSchema,
        bind_robot_spec: Callable[[RobotSpec, ObservationShapeTable], SessionSchema],
    ) -> InitialState:
        """Describe topology on all workers in parallel, bind schema once, and commit in parallel."""

        self._ensure_operational()
        try:
            described = self._run_parallel(self._workers, lambda w: w.adapter.describe_topology(schema))
            _desc0, spec0, shapes0 = described[0]
            for worker, (_desc_i, spec_i, shapes_i) in zip(self._workers[1:], described[1:], strict=True):
                if spec_i != spec0 or shapes_i.shapes != shapes0.shapes:
                    raise ProtocolError(
                        f"worker {worker.index} reported heterogeneous robot topology or observation shapes"
                    )
            bound_schema = bind_robot_spec(spec0, shapes0)
            initial_states = self._run_parallel(
                self._workers, lambda w: w.adapter.commit_initialize(bound_schema, spec0)
            )
            init0 = self._workers[0].adapter.last_initialize_result
            if init0 is not None:
                recorder = RunRecorder(self._config.logging.run_directory)
                recorder.write_resolved_config(self._config)
                recorder.write_manifest_atomic(_build_manifest(self._config, init0))
        except Exception:
            self.close("multi_worker_initialize_failed")
            raise

        values: dict[str, torch.Tensor] = {}
        for name in initial_states[0].values:
            concat = torch.cat([state.values[name] for state in initial_states], dim=0)
            values[name] = concat
            self._value_specs[name] = (tuple(concat.shape[1:]), concat.dtype)
        state_valid = torch.cat([state.state_valid for state in initial_states], dim=0)
        fault_code = torch.cat([state.slot_fault_code for state in initial_states], dim=0)
        episode_index = torch.cat([state.episode_index for state in initial_states], dim=0)
        self._episode_index = episode_index
        return InitialState(values, state_valid, fault_code, episode_index)

    def acknowledge_ready(self) -> None:
        """Acknowledge Ready across all workers in parallel."""

        self._ensure_operational()
        try:
            self._run_parallel(self._workers, lambda w: w.adapter.acknowledge_ready())
        except Exception:
            self.close("multi_worker_ready_failed")
            raise

    def step(self, command: PhysicalCommandBatch, step_decimation: int | None = None) -> TransitionState:
        """Dispatch full-batch commands across all workers in parallel and gather TransitionState."""

        self._ensure_operational()
        sub_commands = [
            PhysicalCommandBatch({name: tensor[w.start : w.end] for name, tensor in command.values.items()})
            for w in self._workers
        ]
        results = self._run_parallel(
            list(zip(self._workers, sub_commands, strict=True)),
            lambda pair: pair[0].adapter.step(pair[1], step_decimation=step_decimation),
        )
        values = {name: torch.cat([res.values[name] for res in results], dim=0) for name in results[0].values}
        state_valid = torch.cat([res.state_valid for res in results], dim=0)
        fault_code = torch.cat([res.slot_fault_code for res in results], dim=0)
        episode_index = torch.cat([res.episode_index for res in results], dim=0)
        self._last_step_timing = _aggregate_max_timings([w.adapter.last_step_timing for w in self._workers])
        return TransitionState(values, state_valid, fault_code, episode_index)

    def reset(
        self,
        reset_mask: torch.Tensor,
        terrain_levels: torch.Tensor | None = None,
        reset_values: torch.Tensor | None = None,
    ) -> PostResetState:
        """Reset only workers whose slice has ``True`` entries in ``reset_mask``."""

        self._ensure_operational()
        mask_vec = reset_mask.to(device=self._device, dtype=torch.bool).reshape(-1)
        if mask_vec.shape != (self.num_slots,):
            raise SessionError("reset mask must be a vector with one value per Slot")

        active: list[tuple[_WorkerSlice, torch.Tensor, torch.Tensor | None, torch.Tensor | None]] = []
        for worker in self._workers:
            local_mask = mask_vec[worker.start : worker.end]
            if bool(local_mask.any()):
                local_levels = None if terrain_levels is None else terrain_levels[worker.start : worker.end]
                local_values = None if reset_values is None else reset_values[worker.start : worker.end]
                active.append((worker, local_mask, local_levels, local_values))

        if not active:
            self._last_reset_timing = {}
            empty_values = {
                name: torch.zeros((self.num_slots, *tail_shape), dtype=dtype, device=self._device)
                for name, (tail_shape, dtype) in self._value_specs.items()
            }
            return PostResetState(
                empty_values,
                mask_vec,
                torch.zeros(self.num_slots, dtype=torch.uint16, device=self._device),
                self._episode_index.clone(),
            )

        reset_start = time.perf_counter()
        sub_results = self._run_parallel(
            active,
            lambda item: item[0].adapter.reset(item[1], item[2], reset_values=item[3]),
        )
        roundtrip_s = time.perf_counter() - reset_start

        if len(active) == len(self._workers):
            merged_values = {
                name: torch.cat([res.values[name] for res in sub_results], dim=0) for name in sub_results[0].values
            }
            fault_code = torch.cat([res.slot_fault_code for res in sub_results], dim=0)
            episode_index = torch.cat([res.episode_index for res in sub_results], dim=0)
            self._episode_index = episode_index
        else:
            ref_values = sub_results[0].values
            specs = {
                name: self._value_specs.get(name, (tuple(tensor.shape[1:]), tensor.dtype))
                for name, tensor in ref_values.items()
            }
            merged_values = {
                name: torch.zeros((self.num_slots, *tail_shape), dtype=dtype, device=self._device)
                for name, (tail_shape, dtype) in specs.items()
            }
            fault_code = torch.zeros(self.num_slots, dtype=torch.uint16, device=self._device)
            episode_index = self._episode_index.clone()
            for (worker, _m, _l, _v), sub in zip(active, sub_results, strict=True):
                for name, out_tensor in merged_values.items():
                    out_tensor[worker.start : worker.end] = sub.values[name]
                fault_code[worker.start : worker.end] = sub.slot_fault_code
                episode_index[worker.start : worker.end] = sub.episode_index
            self._episode_index = episode_index

        aggregated = _aggregate_max_timings([item[0].adapter.last_reset_timing for item in active])
        aggregated["client_reset_roundtrip"] = roundtrip_s
        self._last_reset_timing = aggregated
        return PostResetState(merged_values, mask_vec, fault_code, episode_index)

    def apply_event(self, effect: EventEffect) -> Mapping[str, Any]:
        """Partition an event effect across workers whose masks select any rows."""

        self._ensure_operational()
        mask_vec = effect.mask.detach().to(device="cpu", dtype=torch.bool).reshape(-1)
        if mask_vec.numel() != self.num_slots:
            raise SessionError("event mask must contain one value per Slot")
        active: list[tuple[_WorkerSlice, EventEffect]] = []
        for worker in self._workers:
            local_mask = effect.mask[worker.start : worker.end]
            if bool(local_mask.any()):
                local_values = effect.values[worker.start : worker.end]
                active.append(
                    (
                        worker,
                        EventEffect(kind=effect.kind, values=local_values, mask=local_mask),
                    )
                )
        if not active:
            return {"applied": True, "kind": effect.kind}

        responses = self._run_parallel(active, lambda item: item[0].adapter.apply_event(item[1]))
        combined: dict[str, Any] = {"applied": True, "kind": effect.kind}
        merged_levels: list[dict[str, int]] = []
        has_terrain_levels = False
        for (worker, _local_effect), response in zip(active, responses, strict=True):
            levels = response.get("terrain_levels")
            if isinstance(levels, list):
                has_terrain_levels = True
                for item in levels:
                    if not isinstance(item, Mapping):
                        continue
                    slot_id = item.get("slot_id")
                    level = item.get("level")
                    if isinstance(slot_id, int) and isinstance(level, int):
                        merged_levels.append(
                            {
                                "slot_id": int(slot_id) + worker.start,
                                "level": int(level),
                            }
                        )
        if has_terrain_levels:
            combined["terrain_levels"] = merged_levels
        return combined

    def close(self, reason: str = "session_close") -> None:
        """Close all worker sessions in parallel once without leaving orphaned processes."""

        if self._closed:
            return
        self._closed = True
        first_error: BaseException | None = None
        try:
            futures = [self._executor.submit(worker.adapter.close, reason) for worker in self._workers]
            wait(futures)
            for future in futures:
                exc = future.exception()
                if exc is not None:
                    if first_error is None:
                        first_error = exc
                    else:
                        first_error.add_note(f"worker close failed: {exc}")
        finally:
            self._executor.shutdown(wait=True)
        if first_error is not None:
            raise first_error

    def _ensure_operational(self) -> None:
        if self._failed:
            raise SessionError("multi-worker session has failed")
        if self._closed:
            raise SessionError("multi-worker session is closed")

    def _fail_and_abort(self, error: BaseException, pending: set[Future[Any]]) -> None:
        self._failed = True
        self._closed = True
        for future in pending:
            future.cancel()
        for worker in self._workers:
            try:
                if isinstance(worker.adapter, _AbortableWorkerAdapter):
                    worker.adapter.abort("multi_worker_fault")
                else:
                    worker.adapter.close("multi_worker_fault")
            except Exception as close_exc:
                error.add_note(f"worker {worker.index} abort failed: {close_exc}")
        self._executor.shutdown(wait=False, cancel_futures=True)

    def _run_parallel(self, items: Sequence[Any], fn: Callable[[Any], Any]) -> list[Any]:
        self._ensure_operational()
        futures = [self._executor.submit(fn, item) for item in items]
        done, not_done = wait(futures, return_when=FIRST_EXCEPTION)
        first_error: BaseException | None = None
        for future in futures:
            if future in done:
                exc = future.exception()
                if exc is not None:
                    first_error = exc
                    break
        if first_error is not None:
            self._fail_and_abort(first_error, not_done)
            raise first_error
        return [future.result() for future in futures]
