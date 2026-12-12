"""Verify UERLSession orchestration and Manifest-before-Ready semantics."""

from __future__ import annotations

import copy
import json
import subprocess
from collections.abc import Mapping
from dataclasses import replace
from pathlib import Path
from typing import cast
from uuid import UUID

import pytest

from uerl import ConfigError, ProtocolError, ResolvedRunConfig, SessionConfig, SessionError, UERLSession
from uerl.core.codec import FrameHeader, IBridgeSession, InitializeDescription, InitializeResult
from uerl.core.config import DirectTaskConfig, LaunchMode, LoggingConfig, RslRlRunnerConfig, WorkerConfig
from uerl.core.config.robot import parse_robot_config
from uerl.core.inputs.serialization import input_contract, parse_input_contract
from uerl.runtime.session import SessionState, WorkerProcessController
from uerl.runtime.session.process import PopenFactory


@pytest.mark.parametrize("failure", [None, "missing", "identity", "commit"])
def test_session_input_contract_commit_and_failure_cleanup(tmp_path: Path, failure: str | None) -> None:
    contract = json.loads((Path(__file__).parents[2] / "parity/cases/inputs/contract.json").read_text(encoding="utf-8"))
    requirements = parse_input_contract(contract)

    class InputBridge(_FakeBridge):
        def describe(self, request: dict[str, object]) -> InitializeDescription:
            result = super().describe(request)
            return InitializeDescription(copy.deepcopy(result.response))

    bridge = InputBridge()
    if failure != "missing":
        bridge.effective_worker_config["input_contract"] = copy.deepcopy(contract)
    config = _config(tmp_path / "run")
    config = replace(config, worker=replace(config.worker, inputs=tuple(item.spec for item in requirements)))
    session = UERLSession.open(config, process_controller=WorkerProcessController(), bridge_factory=lambda _: bridge)
    schema: dict[str, object] = {"state_requirements": [], "action_schema": []}
    if failure == "identity":
        bridge.effective_worker_config["input_contract"]["requirements"][0]["spec"]["name"] = "changed"  # type: ignore[index]
    session.describe(schema)
    if failure == "commit":
        bridge.effective_worker_config["input_contract"] = {"version": 1, "requirements": []}
    if failure:
        with pytest.raises((ConfigError, ProtocolError)):
            session.initialize(schema)
        assert session.state is SessionState.FAILED
        assert bridge.closed
        assert not (tmp_path / "run/manifest.yaml").exists()
        return
    session.initialize(schema)
    assert session.input_requirements == requirements
    assert bridge.initialize_request is not None
    assert bridge.initialize_request["worker_config"]["input_contract"] == input_contract(requirements)  # type: ignore[index]
    session.acknowledge_ready()
    session.close("input_contract_test")


class _FakeBridge:
    """Record typed Bridge calls for Session integration tests."""

    def __init__(self) -> None:
        self.events: list[str] = []
        self.ready_hash: str | None = None
        self.initialize_request: dict[str, object] | None = None
        self.closed = False
        self.last_step_timing: dict[str, float] = {}
        self.last_reset_timing: dict[str, float] = {}
        self.effective_worker_config = {
            "num_slots": 1,
            "physics_dt": 1.0 / 60.0,
            "decimation": [1, 1],
            "world_map": "/Engine/Maps/Entry",
        }

    def connect(self) -> dict[str, object]:
        """Record Hello completion and return the selected protocol."""

        self.events.append("connect")
        return {"selected_protocol": {"major": 2, "minor": 0}}

    def describe(self, request: dict[str, object]) -> InitializeDescription:
        """Return the reflected topology before the commit phase."""

        self.events.append("describe")
        result = self.initialize(request)
        self.events.pop()
        self.initialize_request = None
        response = dict(result.response)
        response["phase"] = "describe"
        return InitializeDescription(response)

    def initialize(self, request: dict[str, object]) -> InitializeResult:
        """Record Initialize commit and return the minimal Manifest inputs."""

        self.events.append("initialize")
        self.initialize_request = request
        response = {
            "phase": "commit",
            "selected_protocol": {"major": 2, "minor": 0},
            "build_identity": {"build_id": "ue-build"},
            "effective_worker_config": self.effective_worker_config,
            "selected_schemas": {"state_schema_hash": "a" * 64, "action_schema_hash": "b" * 64},
            "layouts": [
                {"layout_kind": "initial_state", "layout_hash": "c" * 64},
                {"layout_kind": "step_action", "layout_hash": "d" * 64},
            ],
            "seed_derivation_version": "uerl.seed.v1",
            "topology": {
                "body_names": ["base", "body"],
                "body_motion_types": ["kinematic", "simulated"],
                "root_body_index": 0,
                "fixed_base": True,
                "joints": [
                    {
                        "name": "valid_joint",
                        "parent_body_index": 0,
                        "child_body_index": 1,
                        "degrees_of_freedom": 1,
                        "coordinate": "twist",
                        "coordinate_type": "revolute",
                        "unit": "rad",
                        "default_position": 0.0,
                        "lower_limit": -3.14,
                        "upper_limit": 3.14,
                        "child_frame": {
                            "position_metres": [0.0, 0.0, 0.0],
                            "rotation_xyzw": [0.0, 0.0, 0.0, 1.0],
                        },
                        "parent_frame": {
                            "position_metres": [0.0, 0.0, 0.0],
                            "rotation_xyzw": [0.0, 0.0, 0.0, 1.0],
                        },
                    }
                ],
            },
        }
        header = FrameHeader(2, 0, 3, 2, 7, 2, UUID("00112233-4455-4677-8899-aabbccddeeff"), 0x42)
        return InitializeResult(response, header, b"initial")

    def acknowledge_ready(self, manifest_hash: str) -> dict[str, object]:
        """Record Ready and retain the Manifest hash sent by the Session."""

        self.events.append("ready")
        self.ready_hash = manifest_hash
        return {"ready": True}

    def event(self, request: Mapping[str, object]) -> dict[str, object]:
        """Record an event request for the Bridge protocol seam."""

        self.events.append("event")
        return {}

    def step(self, _layout_id: int, _payload: bytes) -> tuple[FrameHeader, bytes]:
        """Record one raw Step and return a scripted response."""

        self.events.append("step")
        return FrameHeader(2, 0, 0x101, 2, 4, 3, UUID("00112233-4455-4677-8899-aabbccddeeff"), 0x42), b"step"

    def reset(self, _layout_id: int, _payload: bytes) -> tuple[FrameHeader, bytes]:
        """Record one raw Reset and return a scripted response."""

        self.events.append("reset")
        return FrameHeader(2, 0, 0x102, 2, 5, 4, UUID("00112233-4455-4677-8899-aabbccddeeff"), 0x42), b"reset"

    def shutdown(self, _reason: str) -> dict[str, object]:
        """Record orderly Bridge shutdown."""

        self.events.append("shutdown")
        return {}

    def close(self) -> None:
        """Record transport close after shutdown or failure cleanup."""

        self.events.append("close")
        self.closed = True


def _config(
    run_directory: Path,
    mode: LaunchMode = LaunchMode.ATTACH,
    robot_asset_path: str = "",
) -> ResolvedRunConfig:
    """Build a resolved Config for Session tests."""

    return ResolvedRunConfig(
        task_id="task",
        task_version="1.0",
        session=SessionConfig(mode=mode),
        worker=WorkerConfig(
            environment_id="environment",
            robot_id="robot",
            robot_asset_path=robot_asset_path,
            run_seed=7,
        ),
        task=DirectTaskConfig(),
        runner=RslRlRunnerConfig(),
        logging=LoggingConfig(run_directory=run_directory),
        normalized_hash="e" * 64,
    )


def _initialize(session: UERLSession, request: dict[str, object]) -> InitializeResult:
    """Drive the formal Describe→Commit lifecycle in Session tests."""

    session.describe(request)
    return session.initialize(request)


def test_session_closes_when_robot_topology_does_not_match_semantics(tmp_path: Path) -> None:
    """Reject a configured Robot before the Session becomes initialized."""
    bridge = _FakeBridge()
    config = _config(tmp_path / "run", robot_asset_path="/Game/Robots/CartPole/SKM_CartPole")
    robot_semantics = parse_robot_config(
        """
actuators:
  - joint: missing
    stiffness: 1.0
    damping: 0.0
    effort_limit: 1.0
    default_pos: 0.0
    action_scale: 1.0
observations:
  - type: joint_position
    joint: missing
reset: {distributions: []}
"""
    )
    config = ResolvedRunConfig(
        task_id=config.task_id,
        task_version=config.task_version,
        session=config.session,
        worker=WorkerConfig(
            environment_id=config.worker.environment_id,
            robot_id=config.worker.robot_id,
            robot_asset_path=config.worker.robot_asset_path,
            robot_semantics=robot_semantics,
            run_seed=config.worker.run_seed,
        ),
        task=config.task,
        runner=config.runner,
        logging=config.logging,
        normalized_hash=config.normalized_hash,
    )

    session = UERLSession.open(
        config,
        process_controller=WorkerProcessController(),
        bridge_factory=lambda _config: bridge,
    )

    with pytest.raises(ConfigError) as raised:
        _initialize(session, {"state_requirements": [], "action_schema": []})

    assert raised.value.code == "UNKNOWN_JOINT"

    assert session.state is SessionState.FAILED
    assert bridge.closed


def test_session_projects_robot_asset_path_into_initialize(tmp_path: Path) -> None:
    """Project the UE object path into the robot provider request only when set."""

    bridge = _FakeBridge()
    session = UERLSession.open(
        _config(tmp_path / "run", robot_asset_path="/Game/Robots/CartPole/SKM_CartPole"),
        process_controller=WorkerProcessController(),
        bridge_factory=lambda _config: bridge,
    )

    _ = _initialize(session, {"state_requirements": [], "action_schema": []})

    assert bridge.initialize_request is not None
    worker_config = bridge.initialize_request["worker_config"]
    assert isinstance(worker_config, dict)
    assert worker_config["world_map"] == "/Engine/Maps/Entry"
    robot = cast(dict[str, object], worker_config["robot"])
    assert robot["asset_path"] == "/Game/Robots/CartPole/SKM_CartPole"
    assert "semantics" not in robot
    session.close("test")


def test_session_rejects_effective_worker_timing_drift(tmp_path: Path) -> None:
    """Reject a Worker that reports timing different from the requested Config."""

    bridge = _FakeBridge()
    bridge.effective_worker_config["decimation"] = [2, 2]
    session = UERLSession.open(
        _config(tmp_path / "run"),
        process_controller=WorkerProcessController(),
        bridge_factory=lambda _config: bridge,
    )

    with pytest.raises(ProtocolError, match="decimation"):
        _initialize(session, {"state_requirements": [], "action_schema": []})

    assert session.state is SessionState.FAILED
    assert bridge.closed


def test_session_persists_manifest_before_ready_and_closes_in_order(tmp_path: Path) -> None:
    """Persist Manifest before ReadyAck and expose raw Bridge transitions."""

    bridge = _FakeBridge()
    session = UERLSession.open(
        _config(tmp_path / "run"),
        process_controller=WorkerProcessController(),
        bridge_factory=lambda _config: bridge,
    )

    assert session.state is SessionState.OPEN
    initial = _initialize(session, {"state_requirements": [], "action_schema": []})
    assert initial.initial_payload == b"initial"
    assert session.robot_spec is None
    assert session.state.value == SessionState.INITIALIZED.value
    assert bridge.events == ["connect", "describe", "initialize"]
    assert (tmp_path / "run" / "manifest.yaml").exists()
    assert session.acknowledge_ready() == {"ready": True}
    assert session.step(0x42, b"action")[1] == b"step"
    assert session.reset(0x42, b"mask")[1] == b"reset"
    session.close("test")

    assert bridge.events == ["connect", "describe", "initialize", "ready", "step", "reset", "shutdown", "close"]
    assert session.state.value == SessionState.CLOSED.value
    assert session.manifest_hash is not None
    print("[VERIFY] VC-006: init=1 step=1 reset=1 shutdown=1 in_flight_max=1")


def test_manifest_write_failure_fails_before_ready(tmp_path: Path) -> None:
    """Fail and close resources when the Run directory cannot be written."""

    blocked = tmp_path / "blocked"
    blocked.write_text("not a directory", encoding="utf-8")
    bridge = _FakeBridge()
    session = UERLSession.open(
        _config(blocked),
        process_controller=WorkerProcessController(),
        bridge_factory=lambda _config: bridge,
    )

    with pytest.raises(OSError, match="blocked"):
        _initialize(session, {"state_requirements": [], "action_schema": []})

    assert session.state is SessionState.FAILED
    assert "ready" not in bridge.events
    assert bridge.closed


def test_open_interruption_closes_bridge_and_worker_ownership(tmp_path: Path) -> None:
    """Cancelling Worker startup must release acquired resources before returning."""

    class InterruptedBridge(_FakeBridge):
        def connect(self) -> dict[str, object]:
            raise KeyboardInterrupt

    bridge = InterruptedBridge()
    controller = WorkerProcessController()
    with pytest.raises(KeyboardInterrupt):
        UERLSession.open(
            _config(tmp_path / "run"),
            process_controller=controller,
            bridge_factory=lambda _config: bridge,
        )

    assert bridge.closed
    assert controller.handle is None


def test_close_releases_worker_ownership_when_transport_close_fails(tmp_path: Path) -> None:
    """An OS socket-close error must not skip the independent Worker cleanup."""

    class CloseFailureBridge(_FakeBridge):
        def close(self) -> None:
            super().close()
            raise OSError("socket close failed")

    bridge = CloseFailureBridge()
    controller = WorkerProcessController()
    session = UERLSession.open(
        _config(tmp_path / "run"),
        process_controller=controller,
        bridge_factory=lambda _config: bridge,
    )
    with pytest.raises(OSError, match="socket close failed"):
        session.close()

    assert controller.handle is None
    assert session.state is SessionState.CLOSED
    session.close()


@pytest.mark.parametrize("failure", ["interrupt", "close", "interrupt_close"])
def test_launch_failure_reclaims_owned_worker(tmp_path: Path, failure: str) -> None:
    """Startup cancellation and socket-close errors both reclaim a launched Worker."""

    class Process:
        def __init__(self) -> None:
            self.terminated = False
            self.waits = 0

        def poll(self) -> int | None:
            return 0 if self.terminated else None

        def wait(self, timeout: float | None = None) -> int:
            self.waits += 1
            if not self.terminated:
                raise subprocess.TimeoutExpired("Worker.exe", timeout or 0.0)
            return 0

        def terminate(self) -> None:
            self.terminated = True

    class FailingBridge(_FakeBridge):
        def connect(self) -> dict[str, object]:
            if failure in {"interrupt", "interrupt_close"}:
                raise KeyboardInterrupt
            return super().connect()

        def close(self) -> None:
            super().close()
            if failure in {"close", "interrupt_close"}:
                raise OSError("socket close failed")

    process = Process()
    controller = WorkerProcessController(
        popen_factory=cast(PopenFactory, lambda _args, **_kwargs: process),
    )
    bridge = FailingBridge()
    config = replace(
        _config(tmp_path / "run"),
        session=SessionConfig(mode=LaunchMode.LAUNCH, worker_executable=Path("Worker.exe"), port=7777),
    )

    def _open_and_close() -> None:
        session = UERLSession.open(
            config,
            process_controller=controller,
            bridge_factory=lambda _config: bridge,
        )
        session.close()

    with pytest.raises(KeyboardInterrupt if failure != "close" else OSError):
        _open_and_close()

    assert bridge.closed
    assert controller.handle is None
    assert process.terminated
    assert process.waits == 2


@pytest.mark.parametrize(
    "phase",
    ["build", "connect", "describe", "initialize", "ready", "step", "reset", "event", "shutdown"],
)
def test_session_preserves_primary_failure_when_cleanup_also_fails(
    tmp_path: Path,
    phase: str,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    """Keep the failing exchange visible and attempt both independent cleanup paths."""

    class CloseFailureBridge(_FakeBridge):
        def close(self) -> None:
            super().close()
            raise OSError("socket close failed")

    class CloseFailureController(WorkerProcessController):
        def close(self, reason: str = "session_close") -> None:
            super().close(reason)
            raise OSError("process cleanup failed")

    bridge = CloseFailureBridge()
    controller = CloseFailureController()
    primary = ProtocolError(f"{phase} exchange failed")

    def fail(*_args: object, **_kwargs: object) -> object:
        raise primary

    def build(config: SessionConfig) -> IBridgeSession:
        del config
        if phase == "build":
            raise primary
        return cast(IBridgeSession, bridge)

    session: UERLSession | None = None
    request: dict[str, object] = {"state_requirements": [], "action_schema": []}

    def _exercise_phase() -> None:
        nonlocal session
        if phase == "connect":
            monkeypatch.setattr(bridge, "connect", fail)
        session = UERLSession.open(
            _config(tmp_path / "run"),
            process_controller=controller,
            bridge_factory=build,
        )
        if phase == "describe":
            monkeypatch.setattr(bridge, "describe", fail)
            session.describe(request)
        session.describe(request)
        if phase == "initialize":
            monkeypatch.setattr(bridge, "initialize", fail)
        session.initialize(request)
        if phase == "ready":
            monkeypatch.setattr(bridge, "acknowledge_ready", fail)
        session.acknowledge_ready()
        if phase == "step":
            monkeypatch.setattr(bridge, "step", fail)
            session.step(0x42, b"action")
        elif phase == "reset":
            monkeypatch.setattr(bridge, "reset", fail)
            session.reset(0x42, b"mask")
        elif phase == "event":
            monkeypatch.setattr(bridge, "event", fail)
            session.event({})
        elif phase == "shutdown":
            monkeypatch.setattr(bridge, "shutdown", fail)
            session.close()

    with pytest.raises(ProtocolError) as raised:
        _exercise_phase()

    assert raised.value is primary
    notes = "\n".join(raised.value.__notes__)
    assert "process cleanup failed" in notes
    assert controller.handle is None
    if phase != "build":
        assert bridge.closed
        assert "socket close failed" in notes
    if session is not None:
        assert session.state is (SessionState.CLOSED if phase == "shutdown" else SessionState.FAILED)


@pytest.mark.parametrize("operation", ["initialize", "ready"])
def test_invalid_state_failure_survives_cleanup_error(tmp_path: Path, operation: str) -> None:
    """State validation stays distinguishable from a later socket-close failure."""

    class CloseFailureBridge(_FakeBridge):
        def close(self) -> None:
            super().close()
            raise OSError("socket close failed")

    bridge = CloseFailureBridge()
    controller = WorkerProcessController()
    session = UERLSession.open(
        _config(tmp_path / "run"),
        process_controller=controller,
        bridge_factory=lambda _config: bridge,
    )
    message = "preceding Describe" if operation == "initialize" else "state open"
    call = (
        (lambda: session.initialize({"state_requirements": [], "action_schema": []}))
        if operation == "initialize"
        else session.acknowledge_ready
    )
    with pytest.raises(SessionError, match=message) as raised:
        call()

    assert session.state is SessionState.FAILED
    assert bridge.closed
    assert controller.handle is None
    assert "socket close failed" in "\n".join(raised.value.__notes__)


def test_close_retains_first_cleanup_error_without_exchange_failure(tmp_path: Path) -> None:
    """Successful Shutdown still exposes both Bridge and Worker cleanup failures."""

    class CloseFailureBridge(_FakeBridge):
        def close(self) -> None:
            super().close()
            raise OSError("socket close failed")

    class CloseFailureController(WorkerProcessController):
        def close(self, reason: str = "session_close") -> None:
            super().close(reason)
            raise OSError("process cleanup failed")

    bridge = CloseFailureBridge()
    controller = CloseFailureController()
    session = UERLSession.open(
        _config(tmp_path / "run"),
        process_controller=controller,
        bridge_factory=lambda _config: bridge,
    )
    with pytest.raises(OSError, match="socket close failed") as raised:
        session.close()

    assert "process cleanup failed" in "\n".join(raised.value.__notes__)
    assert bridge.events == ["connect", "shutdown", "close"]
    assert controller.handle is None
    assert session.state is SessionState.CLOSED
    session.close()
    assert bridge.events.count("close") == 1
