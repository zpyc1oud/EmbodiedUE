"""Unit tests for Stage 1D multi-worker sessions, log isolation, and standalone launch args."""

from __future__ import annotations

import threading
import time
from collections.abc import Mapping
from dataclasses import replace
from pathlib import Path
from typing import Any, cast

import pytest
import torch

from uerl import ConfigError, ProtocolError, ResolvedRunConfig, SessionConfig, SessionError
from uerl.core.codec import InitializeDescription
from uerl.core.config import (
    DirectTaskConfig,
    LaunchMode,
    LoggingConfig,
    PresentationMode,
    RslRlRunnerConfig,
    WorkerConfig,
)
from uerl.core.config.robot import ObsType, RobotSpec, RobotTopology
from uerl.core.config.snapshot import decode_worker_args
from uerl.core.direct.robot_observation import ObservationShapeTable
from uerl.core.direct.types import (
    InitialState,
    PhysicalCommandBatch,
    PostResetState,
    SessionSchema,
    TransitionState,
)
from uerl.core.mdp.lib.events import EventEffect
from uerl.runtime.session.multi_worker import MultiWorkerDirectSession, partition_slot_ranges
from uerl.runtime.session.process import PopenFactory
from uerl.runtime.session.worker import UERLSession
from uerl.training.configuration import build_launch_overrides


def _robot_spec() -> RobotSpec:
    return RobotSpec(
        actuators=(),
        observations=(),
        reset=(),
        body_names=("root",),
        topology=RobotTopology(
            body_names=("root",),
            body_motion_types=("simulated",),
            root_body_index=0,
            fixed_base=False,
            joints=(),
        ),
    )


def _config(
    run_dir: Path,
    *,
    slot_count: int = 8,
    mode: LaunchMode = LaunchMode.LAUNCH,
    presentation: PresentationMode = PresentationMode.NONE,
    worker_args: tuple[str, ...] = ("/Engine/Maps/Entry", "-uerlport=11111"),
) -> ResolvedRunConfig:
    return ResolvedRunConfig(
        task_id="UERL-Test-v0",
        task_version="1.0.0",
        session=SessionConfig(
            mode=mode,
            worker_executable=Path("UERLHost.exe"),
            worker_args=worker_args,
            map_path="/Engine/Maps/Entry",
            port=11111,
            presentation_mode=presentation,
        ),
        worker=WorkerConfig(
            slot_count=slot_count,
            physics_dt=0.005,
            decimation=(4, 4),
            environment_id="test.env",
            robot_id="test.robot",
            run_seed=100,
        ),
        task=DirectTaskConfig(),
        runner=RslRlRunnerConfig(rollout_length=4, max_iterations=1, device="cpu"),
        logging=LoggingConfig(run_directory=run_dir),
        normalized_hash="0" * 64,
    )


class _FakeWorkerSession:
    def __init__(self, config: ResolvedRunConfig, spec: RobotSpec) -> None:
        self.config = config
        self.num_slots = config.worker.slot_count
        self.input_requirements: tuple[object, ...] = ()
        self._spec = spec
        self._shapes = ObservationShapeTable({ObsType.BODY_POSE: (7,)})
        self._episode = torch.full((self.num_slots,), 1 + config.worker.run_seed - 100, dtype=torch.uint64)
        self.describe_calls = 0
        self.commit_calls = 0
        self.ready_calls = 0
        self.step_calls: list[tuple[torch.Tensor, int | None]] = []
        self.reset_calls: list[tuple[torch.Tensor, torch.Tensor | None]] = []
        self.event_calls: list[EventEffect] = []
        self.close_calls: list[str] = []
        self._last_step_timing: dict[str, float] = {}
        self._last_reset_timing: dict[str, float] = {}

    @property
    def descriptor(self) -> Mapping[str, Any]:
        return {"available_state_schema": [], "worker_seed": self.config.worker.run_seed}

    @property
    def last_step_timing(self) -> Mapping[str, float]:
        return self._last_step_timing

    @property
    def last_reset_timing(self) -> Mapping[str, float]:
        return self._last_reset_timing

    @property
    def last_initialize_result(self) -> None:
        return None

    def describe_topology(
        self,
        schema: SessionSchema,
    ) -> tuple[InitializeDescription, RobotSpec, ObservationShapeTable]:
        del schema
        self.describe_calls += 1
        return InitializeDescription(dict(self.descriptor)), self._spec, self._shapes

    def commit_initialize(
        self,
        bound_schema: SessionSchema,
        robot_spec: RobotSpec | None = None,
    ) -> InitialState:
        del bound_schema, robot_spec
        self.commit_calls += 1
        base = float(self.config.worker.run_seed)
        values = {"robot.body.root.body_pose": torch.full((self.num_slots, 7), base, dtype=torch.float32)}
        return InitialState(
            values,
            torch.ones(self.num_slots, dtype=torch.bool),
            torch.zeros(self.num_slots, dtype=torch.uint16),
            self._episode.clone(),
        )

    def acknowledge_ready(self) -> None:
        self.ready_calls += 1

    def step(self, command: PhysicalCommandBatch, step_decimation: int | None = None) -> TransitionState:
        act = command["robot.actuator.target"].clone()
        self.step_calls.append((act, step_decimation))
        self._last_step_timing = {"server_total_ms": 1.0 + float(self.config.worker.run_seed - 100)}
        values = {"robot.body.root.body_pose": torch.cat([act, torch.zeros((self.num_slots, 5))], dim=1)}
        return TransitionState(
            values,
            torch.ones(self.num_slots, dtype=torch.bool),
            torch.zeros(self.num_slots, dtype=torch.uint16),
            self._episode.clone(),
        )

    def reset(
        self,
        reset_mask: torch.Tensor,
        terrain_levels: torch.Tensor | None = None,
        reset_values: torch.Tensor | None = None,
    ) -> PostResetState:
        del reset_values
        self.reset_calls.append((reset_mask.clone(), None if terrain_levels is None else terrain_levels.clone()))
        ep_i64 = self._episode.to(torch.int64)
        self._episode = torch.where(reset_mask, ep_i64 + 10, ep_i64).to(torch.uint64)
        fill = 99.0 + float(self.config.worker.run_seed - 100)
        values = {"robot.body.root.body_pose": torch.full((self.num_slots, 7), fill, dtype=torch.float32)}
        self._last_reset_timing = {"client_reset_encode": 0.002}
        return PostResetState(
            values,
            reset_mask.clone(),
            torch.zeros(self.num_slots, dtype=torch.uint16),
            self._episode.clone(),
        )

    def apply_event(self, effect: EventEffect) -> Mapping[str, Any]:
        self.event_calls.append(effect)
        selected = torch.nonzero(effect.mask, as_tuple=False).flatten().tolist()
        if effect.kind == "terrain_tier_params":
            return {
                "applied": True,
                "kind": effect.kind,
                "terrain_levels": [{"slot_id": int(s), "level": 3} for s in selected],
            }
        return {"applied": True, "kind": effect.kind}

    def close(self, reason: str = "session_close") -> None:
        self.close_calls.append(reason)


def test_partition_slot_ranges_splits_evenly_with_remainder() -> None:
    assert partition_slot_ranges(10, 4) == [(0, 3), (3, 6), (6, 8), (8, 10)]
    assert partition_slot_ranges(8, 2) == [(0, 4), (4, 8)]
    with pytest.raises(ConfigError, match="num_workers >= 2"):
        partition_slot_ranges(8, 1)
    with pytest.raises(ConfigError, match="exceed slot_count"):
        partition_slot_ranges(3, 4)


def test_build_launch_overrides_handles_editor_and_standalone_binaries(tmp_path: Path) -> None:
    project = tmp_path / "engine/UERLHost.uproject"
    editor_args = decode_worker_args(
        build_launch_overrides(
            ue_executable=tmp_path / "UnrealEditor-Cmd.exe",
            project=project,
            map_name="/Game/Maps/NewMap",
            port=40100,
        )["session.worker_args"]
    )
    assert editor_args[:3] == [str(project), "/Game/Maps/NewMap", "-game"]

    standalone_args = decode_worker_args(
        build_launch_overrides(
            ue_executable=tmp_path / "UERLHost.exe",
            project=project,
            map_name="/Game/Maps/NewMap",
            port=40101,
        )["session.worker_args"]
    )
    assert standalone_args[0] == "/Game/Maps/NewMap"
    assert "-game" not in standalone_args
    assert str(project) not in standalone_args
    assert "-uerlport=40101" in standalone_args


def test_session_open_omits_perf_log_by_default_and_supports_opt_in(tmp_path: Path) -> None:
    import json

    from uerl.core.direct.profiling import StageProfiler
    from uerl.runtime.session.process import WorkerProcessController

    launched: list[list[str]] = []

    class _FakeProc:
        def poll(self) -> int:
            return 0

    class _FakeBridge:
        def connect(self) -> dict[str, object]:
            return {"selected_protocol": {"major": 2, "minor": 0}}

        def shutdown(self, _reason: str = "session_close") -> dict[str, object]:
            return {"final_step_count": "0"}

        def close(self) -> None:
            return None

    def popen(args: list[str], **_kwargs: object) -> _FakeProc:
        launched.append(args)
        return _FakeProc()

    default_dir = tmp_path / "run/default_worker"
    default_cfg = _config(default_dir)
    assert default_cfg.logging.enable_perf_log is False
    controller = WorkerProcessController(popen_factory=cast(PopenFactory, popen))
    session = UERLSession.open(default_cfg, process_controller=controller, bridge_factory=lambda _c: _FakeBridge())  # type: ignore[arg-type]
    session.close("done")

    assert len(launched) == 1
    expected_log = f"-abslog={(default_dir.resolve() / 'worker.log').as_posix()}"
    assert expected_log in launched[0]
    assert not any(arg.startswith("-uerlperformancepath=") for arg in launched[0])
    assert list(default_dir.glob("*.jsonl")) == []

    opt_in_dir = tmp_path / "run/opt_in_worker"
    opt_in_cfg = _config(opt_in_dir)
    opt_in_controller = WorkerProcessController(popen_factory=cast(PopenFactory, popen))
    opt_in_session = UERLSession.open(
        opt_in_cfg,
        process_controller=opt_in_controller,
        bridge_factory=lambda _c: _FakeBridge(),  # type: ignore[arg-type]
        enable_perf_log=True,
    )
    opt_in_session.close("done")

    expected_perf = f"-uerlperformancepath={(opt_in_dir.resolve() / 'worker_stage_latency.jsonl').as_posix()}"
    assert expected_perf in launched[1]

    cfg_opt_in_dir = tmp_path / "run/cfg_opt_in_worker"
    cfg_opt_in = replace(
        _config(cfg_opt_in_dir),
        logging=LoggingConfig(run_directory=cfg_opt_in_dir, enable_perf_log=True),
    )
    cfg_controller = WorkerProcessController(popen_factory=cast(PopenFactory, popen))
    cfg_session = UERLSession.open(
        cfg_opt_in,
        process_controller=cfg_controller,
        bridge_factory=lambda _c: _FakeBridge(),  # type: ignore[arg-type]
    )
    cfg_session.close("done")

    expected_cfg_perf = f"-uerlperformancepath={(cfg_opt_in_dir.resolve() / 'worker_stage_latency.jsonl').as_posix()}"
    assert expected_cfg_perf in launched[2]

    default_profiler = StageProfiler(
        rollout_length=2,
        jsonl_path=(default_dir / "stage_latency.jsonl") if default_cfg.logging.enable_perf_log else None,
    )
    default_profiler.commit_step()
    default_profiler.commit_step()
    assert list(default_dir.glob("*.jsonl")) == []

    opt_in_jsonl = cfg_opt_in_dir / "stage_latency.jsonl"
    opt_in_profiler = StageProfiler(
        rollout_length=2,
        jsonl_path=opt_in_jsonl if cfg_opt_in.logging.enable_perf_log else None,
    )
    opt_in_profiler.commit_step()
    opt_in_profiler.commit_step()
    lines = opt_in_jsonl.read_text(encoding="utf-8").splitlines()
    assert len(lines) == 1
    record = json.loads(lines[0])
    assert record["iteration"] == 0
    assert record["steps"] == 2


def test_multi_worker_session_rejects_invalid_modes(tmp_path: Path) -> None:
    with pytest.raises(ConfigError, match="launch"):
        MultiWorkerDirectSession.open(_config(tmp_path / "a", mode=LaunchMode.ATTACH), num_workers=2)
    with pytest.raises(ConfigError, match="presentation_mode='none'"):
        MultiWorkerDirectSession.open(
            _config(tmp_path / "b", presentation=PresentationMode.VIEWPORT),
            num_workers=2,
        )


def test_multi_worker_session_step_sparse_reset_events_and_close(tmp_path: Path) -> None:
    adapters: dict[int, _FakeWorkerSession] = {}
    spec = _robot_spec()

    def make_worker(cfg: ResolvedRunConfig, _dev: object) -> _FakeWorkerSession:
        worker = _FakeWorkerSession(cfg, spec)
        adapters[cfg.worker.run_seed - 100] = worker
        return worker

    session = MultiWorkerDirectSession.open(
        _config(tmp_path / "run", slot_count=10),
        num_workers=4,
        worker_factory=make_worker,
        port_allocator=lambda n: [50000 + i for i in range(n)],
    )
    ordered = [adapters[i] for i in range(4)]
    assert len(ordered) == 4
    assert [w.config.worker.slot_count for w in ordered] == [3, 3, 2, 2]
    assert [w.config.session.port for w in ordered] == [50000, 50001, 50002, 50003]
    assert all(f"-uerlport={50000 + w.config.worker.run_seed - 100}" in w.config.session.worker_args for w in ordered)
    assert [w.config.logging.run_directory.name for w in ordered] == [
        "worker_0",
        "worker_1",
        "worker_2",
        "worker_3",
    ]

    bind_calls = 0

    def bind(robot_spec: RobotSpec, shapes: ObservationShapeTable) -> SessionSchema:
        nonlocal bind_calls
        bind_calls += 1
        assert robot_spec == spec
        assert ObsType.BODY_POSE in shapes.shapes
        return SessionSchema(({"name": "robot.body.root.body_pose", "dtype": "float32", "shape": [7]},), ())

    init_state = session.initialize_with_robot_spec(SessionSchema((), ()), bind)
    assert bind_calls == 1
    assert init_state["robot.body.root.body_pose"].shape == (10, 7)
    assert init_state["robot.body.root.body_pose"][0, 0].item() == 100.0
    assert init_state["robot.body.root.body_pose"][9, 0].item() == 103.0
    assert torch.equal(init_state.episode_index, torch.tensor([1, 1, 1, 2, 2, 2, 3, 3, 4, 4], dtype=torch.uint64))

    session.acknowledge_ready()
    assert all(adapters[i].ready_calls == 1 for i in range(4))

    actions = torch.arange(20, dtype=torch.float32).reshape(10, 2)
    trans = session.step(PhysicalCommandBatch({"robot.actuator.target": actions}), step_decimation=4)
    assert torch.equal(trans["robot.body.root.body_pose"][:, :2], actions)
    assert all(dec == 4 for i in range(4) for _, dec in adapters[i].step_calls)
    assert session.last_step_timing["server_total_ms"] == 4.0

    # Sparse reset touching ONLY worker 0 (idx 1) and worker 2 (idx 6)
    mask = torch.zeros(10, dtype=torch.bool)
    mask[1] = True
    mask[6] = True
    post = session.reset(mask)
    assert len(adapters[0].reset_calls) == 1
    assert len(adapters[1].reset_calls) == 0
    assert len(adapters[2].reset_calls) == 1
    assert len(adapters[3].reset_calls) == 0
    assert post["robot.body.root.body_pose"][1, 0].item() == 99.0
    assert post["robot.body.root.body_pose"][6, 0].item() == 101.0
    assert post.episode_index[1].item() == 11
    assert post.episode_index[6].item() == 13
    assert post.episode_index[3].item() == 2

    # All-False reset touches zero workers
    empty_post = session.reset(torch.zeros(10, dtype=torch.bool))
    assert len(adapters[0].reset_calls) == 1
    assert torch.equal(empty_post.episode_index, post.episode_index)

    # Apply event touching worker 1 (idx 4) and worker 3 (idx 9) with terrain_levels remapping
    evt_mask = torch.zeros(10, dtype=torch.bool)
    evt_mask[4] = True
    evt_mask[9] = True
    evt_resp = session.apply_event(EventEffect("terrain_tier_params", torch.ones((10, 1)), evt_mask))
    assert evt_resp["terrain_levels"] == [{"slot_id": 4, "level": 3}, {"slot_id": 9, "level": 3}]
    assert len(adapters[0].event_calls) == 0
    assert len(adapters[2].event_calls) == 0

    session.close("done")
    assert all(w.close_calls == ["done"] for w in ordered)


def test_multi_worker_open_cleans_up_on_partial_failure(tmp_path: Path) -> None:
    opened: list[_FakeWorkerSession] = []

    def make_worker(cfg: ResolvedRunConfig, _dev: object) -> _FakeWorkerSession:
        if cfg.worker.run_seed == 101:
            raise SessionError("worker 1 failed")
        worker = _FakeWorkerSession(cfg, _robot_spec())
        opened.append(worker)
        return worker

    with pytest.raises(SessionError, match="worker 1 failed"):
        MultiWorkerDirectSession.open(
            _config(tmp_path / "fail", slot_count=8),
            num_workers=3,
            worker_factory=make_worker,
        )
    assert len(opened) == 2
    assert all(w.close_calls == ["multi_worker_open_failed"] for w in opened)


def test_multi_worker_rejects_heterogeneous_worker_specs(tmp_path: Path) -> None:
    base_spec = _robot_spec()
    other_spec = replace(base_spec, body_names=("other_root",))

    def make_worker(cfg: ResolvedRunConfig, _dev: object) -> _FakeWorkerSession:
        spec = other_spec if cfg.worker.run_seed == 101 else base_spec
        return _FakeWorkerSession(cfg, spec)

    session = MultiWorkerDirectSession.open(
        _config(tmp_path / "hetero", slot_count=4),
        num_workers=2,
        worker_factory=make_worker,
    )
    with pytest.raises(ProtocolError, match="heterogeneous"):
        session.initialize_with_robot_spec(SessionSchema((), ()), lambda _s, _o: SessionSchema((), ()))


def test_cli_train_wires_num_workers(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    from uerl import training
    from uerl.cli import train as train_cli

    captured: list[dict[str, Any]] = []

    def fake_run(config: Any, **kwargs: Any) -> Any:
        captured.append({"config": config, **kwargs})
        return training.TrainingResult(
            task_id=config.task_id,
            run_directory=config.logging.run_directory,
            checkpoint=config.logging.run_directory / "model_final.pt",
            metrics_directory=config.logging.run_directory / "rsl_rl",
            normalized_hash=config.normalized_hash,
            iterations=1,
        )

    monkeypatch.setattr(training, "run_training", fake_run)
    rc = train_cli.main(
        [
            "--task",
            "UERL-PhantomX-Walk-v0",
            "--num-envs",
            "16",
            "--num-workers",
            "4",
            "--run-dir",
            str(tmp_path / "cli-run"),
            "--ue-executable",
            str(tmp_path / "UERLHost.exe"),
            "--project",
            str(tmp_path / "UERLHost.uproject"),
        ]
    )
    assert rc == 0
    assert captured[0]["num_workers"] == 4


class _BlockingFaultWorker(_FakeWorkerSession):
    """Fake worker that either fails immediately or blocks until close() interrupts it."""

    def __init__(
        self,
        config: ResolvedRunConfig,
        spec: RobotSpec,
        *,
        fail_on: str | None = None,
        block_on: str | None = None,
        block_timeout_s: float = 5.0,
    ) -> None:
        super().__init__(config, spec)
        self._fail_on = fail_on
        self._block_on = block_on
        self._block_timeout_s = block_timeout_s
        self.aborted = threading.Event()
        self.entered_block = threading.Event()
        self.unblocked_by_close = False

    def step(self, command: PhysicalCommandBatch, step_decimation: int | None = None) -> TransitionState:
        if self._fail_on == "step":
            raise SessionError("worker 0 step crashed")
        if self._block_on == "step":
            self.entered_block.set()
            self.unblocked_by_close = self.aborted.wait(timeout=self._block_timeout_s)
            raise SessionError("sibling step aborted")
        return super().step(command, step_decimation=step_decimation)

    def reset(
        self,
        reset_mask: torch.Tensor,
        terrain_levels: torch.Tensor | None = None,
        reset_values: torch.Tensor | None = None,
    ) -> PostResetState:
        if self._fail_on == "reset":
            raise SessionError("worker 0 reset crashed")
        if self._block_on == "reset":
            self.entered_block.set()
            self.unblocked_by_close = self.aborted.wait(timeout=self._block_timeout_s)
            raise SessionError("sibling reset aborted")
        return super().reset(reset_mask, terrain_levels=terrain_levels, reset_values=reset_values)

    def close(self, reason: str = "session_close") -> None:
        super().close(reason)
        self.aborted.set()


@pytest.mark.parametrize("failing_op", ["step", "reset"])
def test_multi_worker_fails_fast_aborts_blocked_sibling_and_rejects_subsequent_calls(
    tmp_path: Path,
    failing_op: str,
) -> None:
    workers: dict[int, _BlockingFaultWorker] = {}
    spec = _robot_spec()

    def make_worker(cfg: ResolvedRunConfig, _dev: object) -> _BlockingFaultWorker:
        idx = cfg.worker.run_seed - 100
        worker = _BlockingFaultWorker(
            cfg,
            spec,
            fail_on=failing_op if idx == 0 else None,
            block_on=failing_op if idx == 1 else None,
            block_timeout_s=5.0,
        )
        workers[idx] = worker
        return worker

    session = MultiWorkerDirectSession.open(
        _config(tmp_path / f"fault-{failing_op}", slot_count=4),
        num_workers=2,
        worker_factory=make_worker,
        port_allocator=lambda n: [51000 + i for i in range(n)],
    )
    session.initialize_with_robot_spec(
        SessionSchema((), ()),
        lambda _s, _o: SessionSchema(({"name": "robot.body.root.body_pose", "dtype": "float32", "shape": [7]},), ()),
    )
    session.acknowledge_ready()

    actions = torch.zeros((4, 2), dtype=torch.float32)
    mask = torch.ones(4, dtype=torch.bool)

    def _invoke() -> object:
        if failing_op == "step":
            return session.step(PhysicalCommandBatch({"robot.actuator.target": actions}), step_decimation=4)
        return session.reset(mask)

    start = time.perf_counter()
    with pytest.raises(SessionError, match=f"worker 0 {failing_op} crashed"):
        _invoke()
    elapsed_s = time.perf_counter() - start

    assert elapsed_s < 0.2
    assert workers[0].close_calls == ["multi_worker_fault"]
    assert workers[1].close_calls == ["multi_worker_fault"]
    assert workers[1].aborted.is_set()

    with pytest.raises(SessionError, match="failed"):
        session.step(PhysicalCommandBatch({"robot.actuator.target": actions}), step_decimation=4)
    with pytest.raises(SessionError, match="failed"):
        session.reset(mask)
    with pytest.raises(SessionError, match="failed"):
        session.reset(torch.zeros(4, dtype=torch.bool))

    # Closing an already-failed session is an idempotent no-op.
    session.close("done")
    assert workers[0].close_calls == ["multi_worker_fault"]
    assert workers[1].close_calls == ["multi_worker_fault"]


def test_real_socket_session_abort_unblocks_blocked_recv_without_lock_contention(tmp_path: Path) -> None:
    """Aborting a live UERLSession unblocks SocketTransport.recv() immediately with no lock contention."""
    import socket
    import subprocess

    from uerl.core.codec.frames import HEADER_SIZE, HELLO, PROTOCOL, RESPONSE, FrameHeader
    from uerl.core.codec.json import canonical_json
    from uerl.core.codec.session import SocketBridgeSession
    from uerl.core.codec.transport import SocketTransport
    from uerl.runtime.session.process import WorkerProcessController
    from uerl.runtime.session.worker import SessionState

    client_sock, server_sock = socket.socketpair()
    request_received = threading.Event()
    stop_server = threading.Event()

    def _recv_exact(sock: socket.socket, size: int) -> bytes:
        chunks: list[bytes] = []
        remaining = size
        while remaining:
            data = sock.recv(remaining)
            if not data:
                return b""
            chunks.append(data)
            remaining -= len(data)
        return b"".join(chunks)

    def _peer_server() -> None:
        try:
            raw_header = _recv_exact(server_sock, HEADER_SIZE)
            if len(raw_header) < HEADER_SIZE:
                return
            req_header = FrameHeader.unpack(raw_header)
            _recv_exact(server_sock, req_header.payload_length)
            hello_body = canonical_json({"selected_protocol": {"major": PROTOCOL[0], "minor": PROTOCOL[1]}})
            resp_header = FrameHeader(
                PROTOCOL[0],
                PROTOCOL[1],
                HELLO,
                RESPONSE,
                len(hello_body),
                req_header.sequence,
                req_header.session,
                0,
            )
            server_sock.sendall(resp_header.pack() + hello_body)

            # Read the subsequent Describe request and intentionally hold the socket open without replying.
            next_header_bytes = _recv_exact(server_sock, HEADER_SIZE)
            if len(next_header_bytes) == HEADER_SIZE:
                next_header = FrameHeader.unpack(next_header_bytes)
                _recv_exact(server_sock, next_header.payload_length)
                request_received.set()
            stop_server.wait(timeout=5.0)
        except OSError:
            pass

    class _HungProc:
        def __init__(self) -> None:
            self.terminated = False
            self.killed = False
            self.wait_calls: list[float | None] = []

        def poll(self) -> int | None:
            return 0 if (self.terminated or self.killed) else None

        def wait(self, timeout: float | None = None) -> int:
            self.wait_calls.append(timeout)
            if self.terminated or self.killed:
                return 0
            raise subprocess.TimeoutExpired(cmd=["UERLHost.exe"], timeout=timeout or 0.0)

        def terminate(self) -> None:
            self.terminated = True

        def kill(self) -> None:
            self.killed = True

    hung_proc = _HungProc()
    server_thread = threading.Thread(target=_peer_server, daemon=True)
    server_thread.start()
    try:
        cfg = _config(tmp_path / "real-socket-abort")
        controller = WorkerProcessController(
            popen_factory=cast(PopenFactory, lambda _args, **_kw: hung_proc),
            close_timeout_s=5.0,
        )
        session = UERLSession.open(
            cfg,
            process_controller=controller,
            bridge_factory=lambda _c: SocketBridgeSession(
                "127.0.0.1",
                0,
                transport_factory=lambda _h, _p, _t: SocketTransport(client_sock),
                connect_timeout_s=2.0,
                request_timeout_s=5.0,
                protocol_range=(PROTOCOL[0], 0, PROTOCOL[1]),
            ),
        )

        worker_errors: list[BaseException] = []

        def _blocked_describe() -> None:
            try:
                session.describe({"state_requirements": [], "action_schema": []})
            except BaseException as exc:
                worker_errors.append(exc)

        worker_thread = threading.Thread(target=_blocked_describe, daemon=True)
        worker_thread.start()
        assert request_received.wait(timeout=2.0)
        # Allow the worker thread to enter SocketTransport.recv().
        time.sleep(0.02)

        start = time.perf_counter()
        session.abort("multi_worker_fault")
        worker_thread.join(timeout=2.0)
        elapsed_s = time.perf_counter() - start

        assert not worker_thread.is_alive()
        assert elapsed_s < 0.5
        assert hung_proc.terminated
        assert hung_proc.wait_calls == []
        assert session.state is SessionState.FAILED
        assert len(worker_errors) == 1
        assert isinstance(worker_errors[0], SessionError)
        assert "Bridge session permits only one request in flight" not in repr(worker_errors[0])
        assert not any(
            "Bridge session permits only one request in flight" in note
            for note in getattr(worker_errors[0], "__notes__", ())
        )
    finally:
        stop_server.set()
        server_sock.close()
        server_thread.join(timeout=2.0)


def test_session_open_dynamic_port_handoff_and_explicit_port_compat(tmp_path: Path) -> None:
    from uerl.runtime.session.process import WorkerProcessController

    launched_args: list[list[str]] = []
    bridge_ports: list[int] = []
    seen_port_dirs: list[Path] = []

    class _RunningProc:
        def __init__(self) -> None:
            self.terminated = False

        def poll(self) -> int | None:
            return 0 if self.terminated else None

        def terminate(self) -> None:
            self.terminated = True

        def kill(self) -> None:
            self.terminated = True

        def wait(self, timeout: float | None = None) -> int:
            del timeout
            self.terminated = True
            return 0

    class _FakeBridge:
        def connect(self) -> dict[str, object]:
            return {"selected_protocol": {"major": 2, "minor": 0}}

        def shutdown(self, _reason: str = "session_close") -> dict[str, object]:
            return {"final_step_count": "0"}

        def close(self) -> None:
            return None

    def popen(args: list[str], **_kwargs: object) -> _RunningProc:
        launched_args.append(args)
        for arg in args:
            if arg.startswith("-uerlportfile="):
                port_file = Path(arg.split("=", 1)[1])
                seen_port_dirs.append(port_file.parent)
                assert not port_file.exists()

                def _write(target: Path = port_file) -> None:
                    time.sleep(0.015)
                    tmp = target.with_name(target.name + ".tmp")
                    tmp.write_text("49201\n", encoding="ascii")
                    tmp.replace(target)

                threading.Thread(target=_write, daemon=True).start()
        return _RunningProc()

    def make_bridge(cfg: SessionConfig) -> _FakeBridge:
        bridge_ports.append(cfg.port)
        return _FakeBridge()

    # Dynamic port (port=0)
    dyn_cfg = replace(
        _config(tmp_path / "dyn"),
        session=replace(
            _config(tmp_path / "dyn").session,
            port=0,
            worker_args=("/Engine/Maps/Entry", "-uerlport=11111"),
        ),
    )
    session = UERLSession.open(
        dyn_cfg,
        process_controller=WorkerProcessController(popen_factory=cast(PopenFactory, popen)),
        bridge_factory=make_bridge,  # type: ignore[arg-type]
    )
    session.close("done")

    assert "-uerlport=0" in launched_args[0]
    assert "-uerlport=11111" not in launched_args[0]
    assert any(a.startswith("-uerlportfile=") for a in launched_args[0])
    assert bridge_ports == [49201]
    assert len(seen_port_dirs) == 1 and not seen_port_dirs[0].exists()

    # Explicit port (> 0) remains backward-compatible with no port file
    explicit_cfg = _config(tmp_path / "explicit")
    session2 = UERLSession.open(
        explicit_cfg,
        process_controller=WorkerProcessController(popen_factory=cast(PopenFactory, popen)),
        bridge_factory=make_bridge,  # type: ignore[arg-type]
    )
    session2.close("done")

    assert "-uerlport=11111" in launched_args[1]
    assert not any(a.startswith("-uerlportfile=") for a in launched_args[1])
    assert bridge_ports == [49201, 11111]


def test_session_open_dynamic_port_fails_fast_on_early_worker_crash(tmp_path: Path) -> None:
    from uerl.runtime.session.process import WorkerProcessController

    class _ImmediateCrashProc:
        def poll(self) -> int | None:
            return 2

        def terminate(self) -> None:
            return None

        def kill(self) -> None:
            return None

        def wait(self, timeout: float | None = None) -> int:
            del timeout
            return 2

    port_dirs: list[Path] = []

    def popen(args: list[str], **_kwargs: object) -> _ImmediateCrashProc:
        for arg in args:
            if arg.startswith("-uerlportfile="):
                port_dirs.append(Path(arg.split("=", 1)[1]).parent)
        return _ImmediateCrashProc()

    cfg = replace(
        _config(tmp_path / "crash"),
        session=replace(_config(tmp_path / "crash").session, port=0, connect_timeout_s=30.0),
    )
    controller = WorkerProcessController(popen_factory=cast(PopenFactory, popen))

    start = time.perf_counter()
    with pytest.raises(SessionError, match=r"exited with code 2.*worker\.log"):
        UERLSession.open(cfg, process_controller=controller)
    elapsed_s = time.perf_counter() - start

    assert elapsed_s < 0.2
    assert controller.handle is None
    assert len(port_dirs) == 1 and not port_dirs[0].exists()


def test_multi_worker_default_uses_ephemeral_port_zero_without_probe(tmp_path: Path) -> None:
    import uerl.runtime.session.multi_worker as multi_worker_mod

    assert not hasattr(multi_worker_mod, "_allocate_distinct_ports")

    seen_configs: list[ResolvedRunConfig] = []
    spec = _robot_spec()

    def make_worker(cfg: ResolvedRunConfig, _dev: object) -> _FakeWorkerSession:
        seen_configs.append(cfg)
        return _FakeWorkerSession(cfg, spec)

    session = MultiWorkerDirectSession.open(
        _config(tmp_path / "ephemeral", slot_count=6),
        num_workers=3,
        worker_factory=make_worker,
    )
    session.close("done")

    assert len(seen_configs) == 3
    assert all(cfg.session.port == 0 for cfg in seen_configs)
    assert all("-uerlport=0" in cfg.session.worker_args for cfg in seen_configs)


def test_build_launch_overrides_defaults_to_ephemeral_port_zero(tmp_path: Path) -> None:
    overrides = build_launch_overrides(
        ue_executable=tmp_path / "UERLHost.exe",
        project=tmp_path / "UERLHost.uproject",
        map_name="/Game/Maps/NewMap",
    )
    assert overrides["session.port"] == "0"
    assert "-uerlport=0" in decode_worker_args(overrides["session.worker_args"])


def test_multi_worker_perf_log_defaults_off_and_propagates_opt_in(tmp_path: Path) -> None:
    seen_default: list[ResolvedRunConfig] = []
    seen_opt_in: list[ResolvedRunConfig] = []
    spec = _robot_spec()

    def make_default(cfg: ResolvedRunConfig, _dev: object) -> _FakeWorkerSession:
        seen_default.append(cfg)
        return _FakeWorkerSession(cfg, spec)

    def make_opt_in(cfg: ResolvedRunConfig, _dev: object) -> _FakeWorkerSession:
        seen_opt_in.append(cfg)
        return _FakeWorkerSession(cfg, spec)

    session_default = MultiWorkerDirectSession.open(
        _config(tmp_path / "perf-default", slot_count=4),
        num_workers=2,
        worker_factory=make_default,
    )
    session_default.close("done")
    assert len(seen_default) == 2
    assert all(cfg.logging.enable_perf_log is False for cfg in seen_default)

    session_opt_in = MultiWorkerDirectSession.open(
        _config(tmp_path / "perf-opt-in", slot_count=4),
        num_workers=2,
        worker_factory=make_opt_in,
        enable_perf_log=True,
    )
    session_opt_in.close("done")
    assert len(seen_opt_in) == 2
    assert all(cfg.logging.enable_perf_log is True for cfg in seen_opt_in)
