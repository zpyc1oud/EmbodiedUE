from __future__ import annotations

import importlib
import sys
from collections.abc import Callable, Iterator, Mapping
from dataclasses import dataclass, replace
from importlib.metadata import EntryPoint, EntryPoints
from pathlib import Path
from typing import Any, TypeVar, cast

import pytest
import torch

from kinegen import KineGenDirectEnv, UEWorkerSession
from kinegen.core.config.models import DirectTaskConfig
from kinegen.core.config.robot import RobotSpec
from kinegen.core.direct import (
    InitialState,
    PhysicalCommandBatch,
    PostResetState,
    SessionSchema,
    TransitionState,
    robot_actuator_action_schema,
    robot_observation_schema,
)
from kinegen.core.direct.capabilities import CapabilityStatus
from kinegen.core.direct.manager_task import ManagerBasedTask
from kinegen.core.direct.robot_observation import ObservationShapeTable
from kinegen.core.direct.task import DirectTask
from kinegen.core.direct.types import StateBatch
from kinegen.core.mdp.lib.events import EventEffect
from kinegen.tasks.cartpole import (
    CartPoleTaskConfig,
    create_cartpole_registration,
)
from kinegen.tasks.registry import TaskRegistration, create_default_registry
from kinegen.training.rsl_rl import KineGenVecEnvWrapper
from tests.python.builders import CARTPOLE_SHAPES, build_cartpole_robot_spec

EXTERNAL_TASK_ID = "Test-CartPole-Minimal"
EXTERNAL_ENTRY_POINT = "test-minimal-cartpole"
EXTERNAL_MANAGER_TASK_ID = "Test-CartPole-Manager"
EXTERNAL_MANAGER_ENTRY_POINT = "test-manager-cartpole"
_OBSERVATION_FIELDS = (
    "robot.joint.pole.joint_position",
    "robot.joint.pole.joint_velocity",
    "robot.joint.cart.joint_position",
    "robot.joint.cart.joint_velocity",
)
_ACTION_FIELD = "robot.actuator.target"
_SLOT_COUNT = 4
_StateBatchT = TypeVar("_StateBatchT", bound=StateBatch)


def _external_config() -> CartPoleTaskConfig:

    return replace(CartPoleTaskConfig(), rew_scale_pole_pos=-2.0, max_episode_steps=3)


def _create_external_minimal_task(
    config: DirectTaskConfig,
    *,
    robot_spec: RobotSpec | None = None,
) -> DirectTask:
    package_source = Path(__file__).resolve().parents[3] / "examples" / "external-direct-cartpole" / "src"
    package_source_text = str(package_source)
    inserted = package_source_text not in sys.path
    if inserted:
        sys.path.insert(0, package_source_text)
    previous_module = sys.modules.pop("example_direct_cartpole", None)
    try:
        direct_example = importlib.import_module("example_direct_cartpole")
        task = direct_example.create_task(CartPoleTaskConfig.from_direct(config), robot_spec=robot_spec)
        return cast(DirectTask, task)
    finally:
        sys.modules.pop("example_direct_cartpole", None)
        if previous_module is not None:
            sys.modules["example_direct_cartpole"] = previous_module
        if inserted:
            sys.path.remove(package_source_text)


def create_external_minimal_registration() -> TaskRegistration:

    return replace(
        create_cartpole_registration(),
        task_id=EXTERNAL_TASK_ID,
        task_version="0.1.0",
        task_factory=_create_external_minimal_task,
        task_config_factory=_external_config,
    )


def create_external_manager_registration() -> TaskRegistration:

    return replace(
        create_cartpole_registration(),
        task_id=EXTERNAL_MANAGER_TASK_ID,
        task_version="0.1.0",
        task_config_factory=_external_config,
    )


@dataclass(frozen=True)
class _StepResult:
    observations: dict[str, torch.Tensor]
    rewards: torch.Tensor
    terminated: torch.Tensor
    truncated: torch.Tensor
    info: dict[str, Any]


@dataclass(frozen=True)
class _Trajectory:
    initial_observations: dict[str, torch.Tensor]
    steps: tuple[_StepResult, ...]
    session: _ScriptedCartPoleSession


class _ScriptedCartPoleSession:
    def __init__(self, *, expected_decimation: int = 1) -> None:
        self.expected_decimation = expected_decimation
        self.num_slots = _SLOT_COUNT
        self.robot_spec = build_cartpole_robot_spec()
        self.observation_shapes = CARTPOLE_SHAPES
        self.descriptor = {
            "available_state_schema": list(robot_observation_schema(self.robot_spec, self.observation_shapes)),
            "available_action_schema": list(robot_actuator_action_schema(self.robot_spec)),
        }
        self.initial_state = _make_batch(
            InitialState,
            ((0.0, 0.0, 0.0, 0.0),) * _SLOT_COUNT,
            episode_index=(0, 0, 0, 0),
        )
        self.reset_states: tuple[PostResetState, ...] = (
            _make_batch(
                PostResetState,
                ((0.0, 0.0, 0.0, 0.0),) * _SLOT_COUNT,
                episode_index=(0, 0, 0, 0),
            ),
            _make_batch(
                PostResetState,
                (
                    (20.0, 21.0, 22.0, 23.0),
                    (-0.2, 0.0, 1.25, 0.0),
                    (30.0, 31.0, 32.0, 33.0),
                    (0.0, 0.0, 0.0, 0.0),
                ),
                episode_index=(0, 1, 0, 1),
            ),
            _make_batch(
                PostResetState,
                (
                    (0.0, 0.0, -0.1, 0.0),
                    (40.0, 41.0, 42.0, 43.0),
                    (0.0, 0.0, 0.2, 0.0),
                    (50.0, 51.0, 52.0, 53.0),
                ),
                episode_index=(1, 1, 1, 1),
            ),
        )
        self.transitions: tuple[TransitionState, ...] = (
            _make_batch(
                TransitionState,
                (
                    (0.1, 0.2, 0.2, 0.4),
                    (0.4, 0.3, 3.1, 0.5),
                    (0.2, -0.5, -0.5, 0.6),
                    (100.0, 100.0, 100.0, 100.0),
                ),
                valid=(True, True, True, False),
                fault_codes=(0, 0, 0, 9),
                episode_index=(0, 0, 0, 0),
            ),
            _make_batch(
                TransitionState,
                ((0.0, 0.0, 0.0, 0.0),) * _SLOT_COUNT,
                episode_index=(0, 1, 0, 1),
            ),
            _make_batch(
                TransitionState,
                (
                    (0.2, 0.1, 0.3, 0.2),
                    (0.05, 0.2, -0.3, 0.1),
                    (-0.1, 0.4, 1.0, -0.2),
                    (0.3, -0.2, 0.2, 0.3),
                ),
                episode_index=(0, 1, 0, 1),
            ),
        )
        self.step_commands: list[torch.Tensor] = []
        self.reset_masks: list[torch.Tensor] = []
        self._transition_index = 0
        self.close_calls = 0

    def initialize_with_robot_spec(
        self,
        schema: SessionSchema,
        bind_robot_spec: Callable[[RobotSpec, ObservationShapeTable], SessionSchema],
    ) -> InitialState:
        del schema
        bind_robot_spec(self.robot_spec, self.observation_shapes)
        return self.initial_state

    def acknowledge_ready(self) -> None:
        pass

    @property
    def last_step_timing(self) -> Mapping[str, float]:
        return {}

    @property
    def last_reset_timing(self) -> Mapping[str, float]:
        return {}

    def step(
        self,
        command: PhysicalCommandBatch,
        step_decimation: int | None = None,
    ) -> TransitionState:
        assert step_decimation == self.expected_decimation
        self.step_commands.append(command[_ACTION_FIELD].clone())
        state = self.transitions[self._transition_index]
        self._transition_index += 1
        return state

    def reset(
        self,
        reset_mask: torch.Tensor,
        terrain_levels: torch.Tensor | None = None,
        reset_values: torch.Tensor | None = None,
    ) -> PostResetState:
        del terrain_levels, reset_values
        self.reset_masks.append(reset_mask.clone())
        return self.reset_states[len(self.reset_masks) - 1]

    def close(self, reason: str = "session_close") -> None:
        del reason
        self.close_calls += 1

    def apply_event(self, effect: EventEffect) -> Mapping[str, Any]:
        return {"applied": True, "kind": effect.kind}


def _make_batch(
    batch_type: type[_StateBatchT],
    rows: tuple[tuple[float, float, float, float], ...],
    *,
    valid: tuple[bool, ...] = (True, True, True, True),
    fault_codes: tuple[int, ...] = (0, 0, 0, 0),
    episode_index: tuple[int, ...],
) -> _StateBatchT:
    matrix = torch.tensor(rows, dtype=torch.float32)
    values = {name: matrix[:, index : index + 1] for index, name in enumerate(_OBSERVATION_FIELDS)}
    return batch_type(
        values,
        torch.tensor(valid, dtype=torch.bool),
        torch.tensor(fault_codes, dtype=torch.uint16),
        torch.tensor(episode_index, dtype=torch.uint64),
    )


def _run_scripted_trajectory(task: DirectTask, *, scalar_fields: bool = False) -> _Trajectory:
    session = _ScriptedCartPoleSession()
    if scalar_fields:

        def flatten(batch: _StateBatchT) -> _StateBatchT:
            return replace(batch, values={name: value.reshape(-1) for name, value in batch.values.items()})

        session.initial_state = flatten(session.initial_state)
        session.reset_states = tuple(flatten(batch) for batch in session.reset_states)
        session.transitions = tuple(flatten(batch) for batch in session.transitions)
    env = KineGenDirectEnv(session, task)
    try:
        initial = dict(env.get_observations())
        actions = (
            torch.tensor([[0.25], [2.0], [-0.5], [1.5]]),
            torch.zeros(_SLOT_COUNT, 1),
            torch.tensor([[0.1], [-0.2], [0.3], [0.4]]),
        )
        results = []
        for step, action in enumerate(actions, start=1):
            observations, rewards, terminated, truncated, info = env.step(action)
            if step < 3:
                assert not truncated.any()
            results.append(_StepResult(dict(observations), rewards, terminated, truncated, info))
        return _Trajectory(initial, tuple(results), session)
    finally:
        env.close()


def _assert_reviewed_behavior(result: _Trajectory, *, edited_reward: bool) -> None:
    pole_weight = -2.0 if edited_reward else -1.0
    first_rewards = torch.tensor(
        [
            1.0 + pole_weight * 0.01 - 0.004 - 0.001,
            -2.0 + pole_weight * 0.16 - 0.005 - 0.0015,
            1.0 + pole_weight * 0.04 - 0.006 - 0.0025,
            -2.0,
        ]
    )
    third_rewards = torch.tensor(
        [
            1.0 + pole_weight * 0.04 - 0.002 - 0.0005,
            1.0 + pole_weight * 0.0025 - 0.001 - 0.001,
            1.0 + pole_weight * 0.01 - 0.002 - 0.002,
            1.0 + pole_weight * 0.09 - 0.003 - 0.001,
        ]
    )
    first, second, third = result.steps
    torch.testing.assert_close(result.initial_observations["policy"], torch.zeros(_SLOT_COUNT, 4))
    torch.testing.assert_close(first.rewards, first_rewards, atol=1.0e-6, rtol=0.0)
    assert torch.equal(first.terminated, torch.tensor([False, True, False, True]))
    torch.testing.assert_close(
        first.observations["policy"],
        torch.tensor(
            [
                [0.1, 0.2, 0.2, 0.4],
                [-0.2, 0.0, 1.25, 0.0],
                [0.2, -0.5, -0.5, 0.6],
                [0.0, 0.0, 0.0, 0.0],
            ]
        ),
        atol=1.0e-6,
        rtol=0.0,
    )
    torch.testing.assert_close(
        first.info["terminal_observation"]["policy"][1],
        torch.tensor([0.4, 0.3, 3.1, 0.5]),
    )
    torch.testing.assert_close(
        first.info["terminal_observation"]["policy"][3],
        torch.zeros(4),
    )
    assert torch.equal(first.info["terminal_observation_valid"], torch.tensor([True, True, True, False]))
    assert first.info["terminal_raw_state"][_OBSERVATION_FIELDS[0]][3].item() == 100.0
    assert torch.equal(first.info["episode_index"], torch.tensor([0, 1, 0, 1], dtype=torch.uint64))

    assert not second.terminated.any()
    assert second.info["terminal_episode_length"].tolist() == [2, 1, 2, 1]

    assert third.info["terminal_episode_length"].tolist() == [3, 2, 3, 2]
    torch.testing.assert_close(third.rewards, third_rewards, atol=1.0e-6, rtol=0.0)
    assert torch.equal(third.terminated, torch.tensor([False, False, False, False]))
    assert torch.equal(third.truncated, torch.tensor([True, False, True, False]))
    torch.testing.assert_close(
        third.observations["policy"],
        torch.tensor(
            [
                [0.0, 0.0, -0.1, 0.0],
                [0.05, 0.2, -0.3, 0.1],
                [0.0, 0.0, 0.2, 0.0],
                [0.3, -0.2, 0.2, 0.3],
            ]
        ),
        atol=1.0e-6,
        rtol=0.0,
    )
    assert torch.equal(third.info["episode_index"], torch.ones(_SLOT_COUNT, dtype=torch.uint64))
    assert torch.equal(result.session.reset_masks[0], torch.ones(_SLOT_COUNT, dtype=torch.bool))
    assert torch.equal(result.session.reset_masks[1], torch.tensor([False, True, False, True]))
    assert torch.equal(result.session.reset_masks[2], torch.tensor([True, False, True, False]))
    torch.testing.assert_close(result.session.step_commands[0], torch.tensor([[25.0], [100.0], [-50.0], [100.0]]))
    torch.testing.assert_close(result.session.step_commands[2], torch.tensor([[10.0], [-20.0], [30.0], [40.0]]))
    assert result.session.close_calls == 1


def _assert_same_trajectory(left: _Trajectory, right: _Trajectory) -> None:
    for first, second in zip(left.steps, right.steps, strict=True):
        torch.testing.assert_close(first.observations["policy"], second.observations["policy"])
        torch.testing.assert_close(first.rewards, second.rewards)
        assert torch.equal(first.terminated, second.terminated)
        assert torch.equal(first.truncated, second.truncated)
        torch.testing.assert_close(
            first.info["terminal_observation"]["policy"],
            second.info["terminal_observation"]["policy"],
        )


def test_external_minimal_and_manager_entrypoints_match_behavior_and_reward_edit(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    points = EntryPoints(
        [
            EntryPoint(
                name=EXTERNAL_ENTRY_POINT,
                value=(
                    "tests.python.integration.test_direct_task_entrypoint_equivalence:"
                    "create_external_minimal_registration"
                ),
                group="kinegen.tasks",
            ),
            EntryPoint(
                name=EXTERNAL_MANAGER_ENTRY_POINT,
                value=(
                    "tests.python.integration.test_direct_task_entrypoint_equivalence:"
                    "create_external_manager_registration"
                ),
                group="kinegen.tasks",
            ),
        ]
    )
    monkeypatch.setattr("importlib.metadata.entry_points", lambda **kwargs: points)
    registry = create_default_registry(external_tasks=(EXTERNAL_ENTRY_POINT, EXTERNAL_MANAGER_ENTRY_POINT))

    external_config = registry.create_task_config(EXTERNAL_TASK_ID)
    manager_defaults = cast(
        CartPoleTaskConfig,
        registry.create_task_config(EXTERNAL_MANAGER_TASK_ID),
    )
    manager_config = replace(manager_defaults, rew_scale_pole_pos=-2.0, max_episode_steps=3)
    baseline_config = replace(manager_config, rew_scale_pole_pos=-1.0)
    external_task = registry.create_task(EXTERNAL_TASK_ID, external_config)
    manager_task = registry.create_task(EXTERNAL_MANAGER_TASK_ID, manager_config)
    baseline_task = registry.create_task(EXTERNAL_MANAGER_TASK_ID, baseline_config)

    assert type(external_task).__module__ == "example_direct_cartpole"
    assert type(external_task).__name__ == "DirectCartPoleTask"
    assert type(manager_task) is ManagerBasedTask
    assert external_task.capabilities.train.status is CapabilityStatus.SUPPORTED
    assert external_task.capabilities.evaluate.status is CapabilityStatus.SUPPORTED
    assert external_task.capabilities.export.status is CapabilityStatus.UNSUPPORTED
    assert manager_task.capabilities.train.status.value == "unknown"
    external_result = _run_scripted_trajectory(external_task)
    manager_result = _run_scripted_trajectory(manager_task)
    baseline_result = _run_scripted_trajectory(baseline_task)
    assert manager_task.capabilities.train.status.value == "supported"
    assert manager_task.capabilities.evaluate.status is CapabilityStatus.SUPPORTED
    assert manager_task.capabilities.export.status is CapabilityStatus.SUPPORTED

    _assert_reviewed_behavior(external_result, edited_reward=True)
    _assert_reviewed_behavior(manager_result, edited_reward=True)
    _assert_same_trajectory(external_result, manager_result)
    _assert_reviewed_behavior(baseline_result, edited_reward=False)
    assert external_result.steps[0].rewards[0].item() == pytest.approx(0.975)
    assert baseline_result.steps[0].rewards[0].item() == pytest.approx(0.985)
    assert (external_result.steps[0].rewards[0].item() - baseline_result.steps[0].rewards[0].item()) == pytest.approx(
        -0.01
    )


def test_external_direct_task_handles_worker_scalar_fields_and_sparse_reset() -> None:
    task = _create_external_minimal_task(_external_config())
    result = _run_scripted_trajectory(task, scalar_fields=True)
    _assert_reviewed_behavior(result, edited_reward=True)


@pytest.mark.parametrize("register", [create_external_minimal_registration, create_external_manager_registration])
def test_cartpole_rejects_malformed_policy_batches_before_session(register: Callable[[], TaskRegistration]) -> None:

    session = _ScriptedCartPoleSession()
    task = register().task_factory(_external_config())
    wrapper = KineGenVecEnvWrapper(KineGenDirectEnv(session, task))
    try:
        for shape in [(_SLOT_COUNT,), (_SLOT_COUNT, 1, 1), (_SLOT_COUNT, 2)]:
            with pytest.raises(ValueError, match="num_actions"):
                wrapper.step(torch.zeros(shape))
        for dtype in (torch.int64, torch.bool, torch.complex64):
            with pytest.raises(ValueError, match="floating"):
                wrapper.step(torch.zeros(_SLOT_COUNT, 1, dtype=dtype))
        assert not session.step_commands
        wrapper.step(torch.full((_SLOT_COUNT, 1), 1.4))
        torch.testing.assert_close(session.step_commands[0], torch.full((_SLOT_COUNT, 1), 100.0))
    finally:
        wrapper.close()


@pytest.mark.parametrize("inputs", ["missing", "invalid", "empty", "resolved"])
def test_training_records_the_single_bound_managers_clean_policy(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, inputs: str
) -> None:
    from unittest.mock import Mock

    import kinegen.training.runner as module
    from kinegen.core.inputs import InputField, InputSpec, ResolvedInput
    from kinegen.tasks.cartpole import CARTPOLE_TASK_ID
    from kinegen.training import build_run_config, run_training
    from kinegen.training.export_contract import EXPORT_CONTRACT_FILENAME, load_export_contract

    session = _ScriptedCartPoleSession()
    resolved = ResolvedInput(
        spec=InputSpec(name="hinge_pos", provider_id="uerl.test", provider_version=1),
        fields=(InputField("hinge_pos.value", (1,), "radians", "local", "joint_position", "input"),),
    )
    if inputs != "missing":
        value = {"resolved": (resolved,), "empty": (), "invalid": (resolved, None)}[inputs]
        monkeypatch.setattr(session, "input_requirements", value, raising=False)
    registry = Mock(wraps=create_default_registry())
    runner = Mock()
    monkeypatch.setattr(module, "create_default_registry", lambda: registry)
    monkeypatch.setattr(UEWorkerSession, "open", Mock(return_value=session))
    monkeypatch.setattr(module, "KineGenOnPolicyRunner", runner)
    config = build_run_config(
        CARTPOLE_TASK_ID,
        overrides={"worker.slot_count": str(_SLOT_COUNT), "logging.run_directory": str(tmp_path)},
    )
    run_training(config)

    registry.create_task.assert_called_once_with(config.task_id, config.task)
    assert session.close_calls == 1
    task = runner.call_args.args[0].direct_env.task
    assert task.capabilities.export.status is CapabilityStatus.UNKNOWN
    path = tmp_path / EXPORT_CONTRACT_FILENAME
    if inputs in {"missing", "invalid"}:
        assert not path.exists()
        return
    contract = load_export_contract(path)
    assert contract.task_id == config.task_id
    assert contract.robot_id == config.worker.robot_id
    assert contract.observation_plan == task.observation_plan
    assert contract.action_plan == task.action_plan
    assert contract.observation_group_widths == {"policy": 4}
    assert contract.num_actions == 1
    assert contract.input_requirements == ((resolved,) if inputs == "resolved" else ())


def test_manager_training_does_not_require_a_game_control_interface(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    from unittest.mock import Mock

    from kinegen.tasks.cartpole import CARTPOLE_TASK_ID, build_cartpole_composed_cfg
    from kinegen.training import build_run_config, run_training
    from kinegen.training.export_contract import EXPORT_CONTRACT_FILENAME

    monkeypatch.setattr(
        "kinegen.tasks.cartpole.registration.build_cartpole_composed_cfg",
        lambda params, spec: replace(build_cartpole_composed_cfg(params, spec), control_interface=None),
    )
    config = build_run_config(
        CARTPOLE_TASK_ID,
        overrides={
            "worker.slot_count": str(_SLOT_COUNT),
            "runner.device": "cpu",
            "runner.rollout_length": "1",
            "runner.max_iterations": "1",
            "logging.run_directory": str(tmp_path),
        },
    )
    session = _ScriptedCartPoleSession(expected_decimation=config.worker.decimation[0])
    monkeypatch.setattr(session, "input_requirements", (), raising=False)
    monkeypatch.setattr(UEWorkerSession, "open", Mock(return_value=session))

    result = run_training(config)
    assert result.checkpoint.is_file()
    assert len(session.step_commands) == 1
    assert session.close_calls == 1
    assert not (tmp_path / EXPORT_CONTRACT_FILENAME).exists()
    assert (
        "kinegen_export_binding_sha256"
        not in torch.load(result.checkpoint, map_location="cpu", weights_only=True)["infos"]
    )


@pytest.mark.parametrize("case", ["same", "missing", "different", "checkpoint_only"])
def test_programmatic_training_never_pairs_a_stale_contract_with_a_checkpoint(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, case: str
) -> None:
    from unittest.mock import Mock

    import kinegen.training.runner as module
    from kinegen.errors import ConfigError
    from kinegen.tasks.cartpole import CARTPOLE_TASK_ID
    from kinegen.training import build_run_config, run_training
    from kinegen.training.export_contract import EXPORT_CONTRACT_FILENAME, load_export_contract, write_export_contract

    first, second = _ScriptedCartPoleSession(), _ScriptedCartPoleSession()
    if case != "checkpoint_only":
        monkeypatch.setattr(first, "input_requirements", (), raising=False)
    if case != "missing":
        monkeypatch.setattr(second, "input_requirements", (), raising=False)
    monkeypatch.setattr(UEWorkerSession, "open", Mock(side_effect=[first, second]))
    runner = Mock()
    monkeypatch.setattr(module, "KineGenOnPolicyRunner", runner)
    config = build_run_config(
        CARTPOLE_TASK_ID,
        overrides={"worker.slot_count": str(_SLOT_COUNT), "logging.run_directory": str(tmp_path)},
    )
    checkpoint = run_training(config).checkpoint
    checkpoint.write_bytes(b"prior checkpoint")
    path = tmp_path / EXPORT_CONTRACT_FILENAME
    if case == "different":
        old = load_export_contract(path)
        write_export_contract(path, replace(old, observation_group_widths={"policy": 4, "critic": 8}))
    if path.exists():
        with path.open("a", encoding="utf-8") as stream:
            stream.write("# retained original YAML\n")
    before = path.read_bytes() if path.exists() else None
    if case == "same":
        run_training(replace(config, runner=replace(config.runner, checkpoint=checkpoint)))
        runner.return_value.load.assert_called_once()
    else:
        with pytest.raises(ConfigError, match="--run-dir"):
            run_training(config)
        assert runner.call_count == 1
    assert (path.read_bytes() if path.exists() else None) == before
    assert checkpoint.read_bytes() == b"prior checkpoint"
    assert second.close_calls == 1


@pytest.fixture
def export_checkpoint(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Iterator[Path]:
    from unittest.mock import Mock

    from kinegen.core.config.snapshot import resolved_config_to_yaml
    from kinegen.tasks.cartpole import CARTPOLE_TASK_ID
    from kinegen.training import build_run_config, run_training

    config = build_run_config(
        CARTPOLE_TASK_ID,
        overrides={
            "worker.slot_count": str(_SLOT_COUNT),
            "runner.device": "cpu",
            "runner.rollout_length": "1",
            "runner.max_iterations": "1",
            "logging.run_directory": str(tmp_path),
        },
    )
    session = _ScriptedCartPoleSession(expected_decimation=config.worker.decimation[0])
    monkeypatch.setattr(session, "input_requirements", (), raising=False)
    opened = Mock(return_value=session)
    monkeypatch.setattr(UEWorkerSession, "open", opened)
    (tmp_path / "resolved_config.yaml").write_text(resolved_config_to_yaml(config), encoding="utf-8")
    yield run_training(config).checkpoint
    opened.assert_called_once()


def test_offline_export_rejects_another_bindings_plan_before_replacing_output(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str], export_checkpoint: Path
) -> None:
    import yaml

    from kinegen.cli import export as cli
    from kinegen.core.codec import sha256_json
    from kinegen.policy.artifact import PolicyArtifact

    checkpoint = export_checkpoint
    output = tmp_path / "bound.onnx"
    sidecar = tmp_path / "export_contract.yaml"
    original = sidecar.read_text(encoding="utf-8")
    args = ["--checkpoint", str(checkpoint), "--device", "cpu", "--output", str(output)]
    assert cli.main(args) == 0
    PolicyArtifact.read(output).validate()
    before = output.read_bytes()
    capsys.readouterr()

    def unexpected_export(**kwargs: object) -> None:
        pytest.fail("an unbound checkpoint must never reach ONNX generation")

    monkeypatch.setattr("kinegen.training.export._export_policy_artifact", unexpected_export)
    for modification in ("scale", "nonfinite", "rehashed_scale", "rehashed_order"):
        payload = yaml.safe_load(original)
        if modification == "rehashed_order":
            payload["observation_plan"]["groups"]["policy"].reverse()
        else:
            scales = [op["params"] for op in payload["action_plan"]["ops"] if op["op"] == "scale"]
            assert scales[0]["factor"] == 100.0
            scales[0]["factor"] = float("nan") if modification == "nonfinite" else 50.0
        if modification.startswith("rehashed"):
            del payload["binding_sha256"]
            payload["binding_sha256"] = sha256_json(payload)
        sidecar.write_text(yaml.safe_dump(payload), encoding="utf-8")
        assert cli.main(args) == 1
        message = capsys.readouterr().out
        assert "binding" in message
        assert ("infos.kinegen_export_binding_sha256" in message) == modification.startswith("rehashed")
        assert output.read_bytes() == before

    sidecar.write_text(original, encoding="utf-8")
    runtime = yaml.safe_load(original)["robot_runtime"]
    runtime["actuators"][0]["damping"] += 1.0
    override = tmp_path / "runtime.yaml"
    override.write_text(yaml.safe_dump(runtime), encoding="utf-8")
    assert cli.main([*args, "--robot-runtime", str(override)]) == 1
    assert "robot runtime" in capsys.readouterr().out
    assert output.read_bytes() == before

    binding = yaml.safe_load(original)["binding_sha256"]
    for saved in (checkpoint, tmp_path / "rsl_rl" / "model_0.pt"):
        infos = torch.load(saved, map_location="cpu", weights_only=True)["infos"]
        assert infos["kinegen_export_binding_sha256"] == binding
    unsigned = torch.load(checkpoint, map_location="cpu", weights_only=True)
    del unsigned["infos"]["kinegen_export_binding_sha256"]
    torch.save(unsigned, checkpoint)
    assert cli.main(args) == 1
    assert "binding" in capsys.readouterr().out
    assert output.read_bytes() == before


def test_slim_checkpoint_checks_actor_before_construction(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str], export_checkpoint: Path
) -> None:
    from unittest.mock import Mock

    from kinegen.application.run_config import resolve_run_config
    from kinegen.cli import export as cli
    from kinegen.core.config.snapshot import resolved_config_to_yaml
    from kinegen.errors import ConfigError
    from kinegen.policy.artifact import PolicyArtifact
    from kinegen.training import export_policy_offline
    from kinegen.training.export_contract import EXPORT_BINDING_KEY, load_export_contract, write_export_contract

    sidecar = tmp_path / "export_contract.yaml"
    contract = load_export_contract(sidecar)
    config = resolve_run_config(None, tmp_path, {"worker.slot_count": "1"}, strict=True).config
    full = torch.load(export_checkpoint, map_location="cpu", weights_only=True)
    slim = {
        "actor_state_dict": full["actor_state_dict"],
        "infos": {EXPORT_BINDING_KEY: full["infos"][EXPORT_BINDING_KEY]},
    }
    torch.save(slim, export_checkpoint)
    output = tmp_path / "bound.onnx"
    args = ["--device", "cpu", "--output", str(output)]
    assert cli.main(["--run", str(tmp_path), *args]) == 0
    before = output.read_bytes()
    artifact = PolicyArtifact.read(output)
    capsys.readouterr()

    constructor = Mock(side_effect=AssertionError("mismatched weights must not construct the actor"))
    monkeypatch.setattr("kinegen.training.rsl_rl.offline_vecenv.OnPolicyRunner", constructor)
    for key, value in (
        ("activation", "relu"),
        ("actor_class_name", "no.such:Model"),
        ("obs_normalization", True),
        ("hidden_dims", (16, 16)),
    ):
        changed = replace(config, runner=replace(config.runner, parameters={**config.runner.parameters, key: value}))
        with pytest.raises(ConfigError) as mismatch:
            export_policy_offline(
                contract=contract,
                checkpoint=export_checkpoint,
                config=changed,
                output=output,
                metadata=artifact.metadata,
                robot_runtime=contract.robot_runtime,
                timing=contract.timing,
            )
        assert mismatch.value.code == "EXPORT_CONTRACT_MISMATCH"
        assert mismatch.value.path == "actor"
        assert output.read_bytes() == before
    changed = replace(
        config, runner=replace(config.runner, parameters={**config.runner.parameters, "activation": "relu"})
    )
    (tmp_path / "resolved_config.yaml").write_text(resolved_config_to_yaml(changed), encoding="utf-8")
    for source in (["--run", str(tmp_path)], ["--checkpoint", str(export_checkpoint)]):
        assert cli.main([*source, *args]) == 1
        assert "actor settings differ" in capsys.readouterr().out
        assert output.read_bytes() == before

    write_export_contract(sidecar, replace(contract, actor=replace(contract.actor, activation="relu")))
    assert cli.main(["--run", str(tmp_path), *args]) == 1
    assert f"infos.{EXPORT_BINDING_KEY}" in capsys.readouterr().out
    assert output.read_bytes() == before
    constructor.assert_not_called()


def test_train_cli_resume_applies_saved_normalization_on_first_update(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    from unittest.mock import Mock

    from tensorboard.backend.event_processing.event_accumulator import EventAccumulator
    from torch.utils import tensorboard

    from kinegen.cli.main import main
    from kinegen.host import profile as host_profile_module
    from kinegen.tasks.cartpole import CARTPOLE_TASK_ID
    from kinegen.training.rsl_rl.runner import TRAINING_OPTIONS_KEY

    config_file = tmp_path / ".kinegen.toml"
    config_file.write_text("ue_root = 'UE'\nproject = 'host/project.uproject'\n", encoding="utf-8")
    monkeypatch.setattr(host_profile_module, "DEFAULT_CONFIG_PATH", config_file)

    class BufferedWriter(tensorboard.SummaryWriter):
        def __init__(self, *args: Any, **kwargs: Any) -> None:
            super().__init__(*args, **kwargs)
            self.deferred: list[tuple[tuple[Any, ...], dict[str, Any]]] = []

        def add_scalar(self, tag: str, *args: Any, **kwargs: Any) -> None:
            if tag == "Perf/learning_time":
                self.deferred.append(((tag, *args), kwargs))
            else:
                super().add_scalar(tag, *args, **kwargs)

        def close(self) -> None:
            for args, kwargs in self.deferred:
                super().add_scalar(*args, **kwargs)
            self.deferred.clear()
            super().close()

    monkeypatch.setattr(tensorboard, "SummaryWriter", BufferedWriter)

    def train(directory: Path, velocity_offset: float, *args: str) -> dict[str, Any]:
        session = _ScriptedCartPoleSession(expected_decimation=2)
        session.transitions = (
            _make_batch(
                TransitionState,
                tuple((0.0, 0.0, 0.0, velocity_offset + i) for i in range(_SLOT_COUNT)),
                episode_index=(0,) * _SLOT_COUNT,
            ),
        )
        monkeypatch.setattr(UEWorkerSession, "open", Mock(return_value=session))
        argv = ["train", "--task", CARTPOLE_TASK_ID, "--max-iterations", "1", "--run-dir", str(directory)]
        assert main([*argv, *args]) == 0
        metrics = EventAccumulator(str(directory / "rsl_rl")).Reload()
        assert metrics.Tags()["scalars"].count("Perf/learning_time") == 1
        assert len(metrics.Scalars("Perf/learning_time")) == 1
        assert len(session.step_commands) == 1
        assert session.close_calls == 1
        return cast(dict[str, Any], torch.load(directory / "model_final.pt", map_location="cpu", weights_only=True))

    source = tmp_path / "source"
    original = train(
        source,
        0.0,
        "--num-envs",
        str(_SLOT_COUNT),
        "--device",
        "cpu",
        "--runner.rollout_length",
        "1",
        "--runner.parameters.obs_normalization",
        "true",
        "--runner.parameters.num_learning_epochs",
        "1",
        "--runner.parameters.num_mini_batches",
        "1",
    )
    original["infos"][TRAINING_OPTIONS_KEY]["freeze_observation_normalization"] = True
    torch.save(original, source / "frozen.pt")
    before = {p: p.read_bytes() for p in source.rglob("*") if p.is_file()}

    frozen = train(tmp_path / "frozen", 2.0, "--resume", str(source / "frozen.pt"))
    updating = train(tmp_path / "updating", 2.0, "--resume", str(source / "model_final.pt"))

    assert before == {p: p.read_bytes() for p in source.rglob("*") if p.is_file()}
    adam = original["optimizer_state_dict"]["state"]
    assert adam and all(state["step"] == 1 for state in adam.values())
    for result in (frozen, updating):
        steps = result["optimizer_state_dict"]["state"]
        assert steps.keys() == adam.keys()
        assert all(state["step"] == 2 for state in steps.values())
    for key in ("actor_state_dict", "critic_state_dict"):
        previous = original[key]
        for name in ("count", "_mean", "_var", "_std"):
            field = f"obs_normalizer.{name}"
            assert torch.equal(frozen[key][field], previous[field])
        assert previous["obs_normalizer.count"] == 4
        assert updating[key]["obs_normalizer.count"] == 8
        assert previous["obs_normalizer._mean"][0, 3].item() == pytest.approx(1.5)
        assert updating[key]["obs_normalizer._mean"][0, 3].item() == pytest.approx(2.5)
