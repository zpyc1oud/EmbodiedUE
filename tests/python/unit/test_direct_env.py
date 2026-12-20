from __future__ import annotations

from collections.abc import Callable, Mapping
from dataclasses import replace
from typing import Any, cast

import pytest
import torch

from kinegen import DirectTask, KineGenDirectEnv, ResolvedRunConfig, SessionConfig, SessionError
from kinegen.core.config import (
    DirectTaskConfig,
    LaunchMode,
    LoggingConfig,
    RobotSpec,
    RslRlRunnerConfig,
    WorkerConfig,
)
from kinegen.core.direct import (
    CurriculumManager,
    CurriculumStep,
    CurriculumTerm,
    InitialState,
    ObservationShapeTable,
    PhysicalCommandBatch,
    PostResetState,
    SessionSchema,
    StepContext,
    TerminationResult,
    TransitionState,
)
from kinegen.core.mdp.lib.curriculum import TerrainLevelTerm
from kinegen.core.mdp.lib.events import EventEffect
from kinegen.core.mdp.lib.terminations import time_out_seconds
from kinegen.training.rsl_rl import KineGenVecEnvWrapper


class _LifecycleTask(DirectTask):
    def __init__(
        self,
        *,
        max_episode_steps: int = 3,
        slot_fault_reward: float = -7.0,
    ) -> None:
        super().__init__(DirectTaskConfig(max_episode_steps=max_episode_steps, slot_fault_reward=slot_fault_reward))
        self.valid_context_rows: list[int] = []
        self.observed_previous_actions: list[torch.Tensor] = []
        self.reward_previous_actions: list[torch.Tensor] = []
        self.reward_transition_values: list[torch.Tensor] = []
        self.context_transition_dts: list[float | None] = []
        self.observation_control_frame_dts: list[torch.Tensor | None] = []

    @property
    def schema(self) -> SessionSchema:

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

    @property
    def observation_groups(self) -> Mapping[str, tuple[str, ...]]:

        return {"policy": ("state.value",)}

    @property
    def num_actions(self) -> int:

        return 1

    def preprocess_actions(
        self,
        policy_actions: torch.Tensor,
        raw_state: Mapping[str, torch.Tensor],
    ) -> PhysicalCommandBatch:

        return PhysicalCommandBatch({"cmd.force": policy_actions + raw_state["state.value"] * 0})

    def build_observations(
        self,
        raw_state: Mapping[str, torch.Tensor],
        state_valid: torch.Tensor,
        previous_policy_actions: torch.Tensor,
        control_frame_dt: torch.Tensor | None = None,
        episode_elapsed_s: torch.Tensor | None = None,
    ) -> Mapping[str, torch.Tensor]:

        del state_valid, episode_elapsed_s
        self.observed_previous_actions.append(previous_policy_actions.clone())
        self.observation_control_frame_dts.append(None if control_frame_dt is None else control_frame_dt.clone())
        return {"policy": raw_state["state.value"].clone()}

    def compute_terminations(self, context: StepContext) -> TerminationResult:

        self.valid_context_rows.append(int(context.transition_state["state.value"].shape[0]))
        self.context_transition_dts.append(context.transition_dt)
        value = context.transition_state["state.value"].flatten()
        terminated = value >= 1.0
        truncated = (context.episode_steps >= self.max_episode_steps) & ~terminated
        return TerminationResult(terminated, truncated, {"threshold": value})

    def compute_rewards(self, context: StepContext, terminations: TerminationResult) -> torch.Tensor:

        self.reward_previous_actions.append(context.previous_policy_actions.clone())
        value = context.transition_state["state.value"].flatten()
        self.reward_transition_values.append(value.clone())
        return torch.where(terminations.terminated, torch.full_like(value, -2.0), torch.ones_like(value))

    def collect_metrics(
        self,
        context: StepContext,
        terminations: TerminationResult,
    ) -> Mapping[str, torch.Tensor | float]:

        return {"valid_rows": torch.ones(context.episode_steps.shape[0], device=context.episode_steps.device)}


class _FakeDirectSession:
    num_slots = 2

    def __init__(
        self,
        transition: TransitionState,
        post_reset: PostResetState,
        initial_post_reset: PostResetState | None = None,
    ) -> None:
        self.events: list[str] = []
        self.transition = transition
        self.post_reset = post_reset
        self.initial_post_reset = initial_post_reset
        self.reset_masks: list[torch.Tensor] = []
        self.reset_terrain_levels: list[torch.Tensor | None] = []
        self.step_decimations: list[int] = []
        self.applied_events: list[EventEffect] = []
        self.close_calls = 0
        self.descriptor: Mapping[str, Any] = {}
        self.num_slots = int(transition.state_valid.numel())
        self.initial = InitialState(
            {"state.value": torch.zeros_like(transition["state.value"])},
            torch.ones(self.num_slots, dtype=torch.bool),
            torch.zeros(self.num_slots, dtype=torch.uint16),
            torch.zeros(self.num_slots, dtype=torch.uint64),
        )

    @property
    def last_step_timing(self) -> Mapping[str, float]:
        return {}

    @property
    def last_reset_timing(self) -> Mapping[str, float]:
        return {}

    def _record(self, event: str) -> None:
        self.events.append(event)

    def initialize_with_robot_spec(
        self,
        schema: SessionSchema,
        bind_robot_spec: Callable[[RobotSpec, ObservationShapeTable], SessionSchema],
    ) -> InitialState:

        del schema, bind_robot_spec
        self._record("initialize")
        return self.initial

    def acknowledge_ready(self) -> None:

        self._record("ready")

    def step(self, command: PhysicalCommandBatch, step_decimation: int | None = None) -> TransitionState:

        assert step_decimation is not None
        self.step_decimations.append(step_decimation)
        self._record("step")
        assert command["cmd.force"].shape == (self.num_slots, 1)
        return self.transition

    def reset(
        self,
        reset_mask: torch.Tensor,
        terrain_levels: torch.Tensor | None = None,
        reset_values: torch.Tensor | None = None,
    ) -> PostResetState:

        del reset_values
        self._record("reset")
        self.reset_masks.append(reset_mask.clone())
        self.reset_terrain_levels.append(terrain_levels.clone() if terrain_levels is not None else None)
        if len(self.reset_masks) == 1:
            if self.initial_post_reset is not None:
                return self.initial_post_reset
            return PostResetState(
                self.initial.values,
                self.initial.state_valid,
                self.initial.slot_fault_code,
                self.initial.episode_index,
            )
        return self.post_reset

    def apply_event(self, effect: EventEffect) -> Mapping[str, Any]:

        self.applied_events.append(effect)
        self.events.append(f"event:{effect.kind}")
        return {"applied": True, "kind": effect.kind}

    def close(self, reason: str = "session_close") -> None:

        self.close_calls += 1
        self.events.append("close")


class _OffsetCurriculum(CurriculumTerm):
    def __init__(self) -> None:
        self.steps: list[CurriculumStep] = []
        self.resets: list[torch.Tensor] = []

    def transform_state(self, values: Mapping[str, torch.Tensor]) -> Mapping[str, torch.Tensor]:
        return {**values, "state.value": values["state.value"] + 0.5}

    def update(self, step: CurriculumStep) -> Mapping[str, torch.Tensor | float]:
        self.steps.append(step)
        return {"completed": (step.terminated | step.truncated).float().sum()}

    def reset(
        self,
        reset_mask: torch.Tensor,
        post_reset_state: Mapping[str, torch.Tensor],
    ) -> None:
        del post_reset_state
        self.resets.append(reset_mask.clone())


class _OverlappingTerminationTask(_LifecycleTask):
    def compute_terminations(self, context: StepContext) -> TerminationResult:
        result = super().compute_terminations(context)
        return TerminationResult(
            result.terminated,
            context.episode_steps >= self.max_episode_steps,
            result.reason,
        )


def _state(value: list[float], *, valid: list[bool] | None = None, faults: list[int] | None = None) -> TransitionState:
    slot_count = len(value)
    return TransitionState(
        {"state.value": torch.tensor(value, dtype=torch.float32).reshape(slot_count, 1)},
        torch.tensor(valid if valid is not None else [True] * slot_count),
        torch.tensor(faults if faults is not None else [0] * slot_count, dtype=torch.uint16),
        torch.zeros(slot_count, dtype=torch.uint64),
    )


def _post_reset(value: list[float], *, episode_index: list[int] | None = None) -> PostResetState:
    slot_count = len(value)
    if episode_index is None:
        episode_index = [1, 0] if slot_count == 2 else [0] * slot_count
    return PostResetState(
        {"state.value": torch.tensor(value, dtype=torch.float32).reshape(slot_count, 1)},
        torch.ones(slot_count, dtype=torch.bool),
        torch.zeros(slot_count, dtype=torch.uint16),
        torch.tensor(episode_index, dtype=torch.uint64),
    )


def _resolved_config(
    run_seed: int,
    *,
    physics_dt: float = 1.0 / 60.0,
    decimation: tuple[int, int] = (1, 1),
) -> ResolvedRunConfig:

    return ResolvedRunConfig(
        task_id="test.task",
        task_version="1.0.0",
        session=SessionConfig(mode=LaunchMode.ATTACH),
        worker=WorkerConfig(
            slot_count=2,
            physics_dt=physics_dt,
            decimation=decimation,
            run_seed=run_seed,
        ),
        task=DirectTaskConfig(),
        runner=RslRlRunnerConfig(),
        logging=LoggingConfig(),
        normalized_hash="test-hash",
    )


def _variable_env(
    *,
    run_seed: int,
    decimation: tuple[int, int] = (1, 7),
    physics_dt: float = 0.005,
    max_episode_steps: int = 100_000,
) -> tuple[KineGenDirectEnv, _FakeDirectSession, _LifecycleTask]:
    session = _FakeDirectSession(_state([0.2, 0.2]), _post_reset([0.1, 0.1]))
    task = _LifecycleTask(max_episode_steps=max_episode_steps)
    env = KineGenDirectEnv(
        session,
        task,
        resolved_config=_resolved_config(
            run_seed,
            physics_dt=physics_dt,
            decimation=decimation,
        ),
    )
    return env, session, task


@pytest.mark.parametrize("dtype", [torch.float16, torch.bfloat16, torch.float32, torch.float64])
def test_invalid_policy_batch_preserves_decimation_and_raw_history(dtype: torch.dtype) -> None:

    env, session, task = _variable_env(run_seed=7)
    raw = torch.tensor([[1.4], [-0.3]], dtype=dtype)
    env.step(raw)
    before = cast(torch.Tensor, env.random_state_dict()["step_decimation_generator"]).clone()
    with pytest.raises(ValueError, match="num_actions"):
        env.step(torch.zeros(2, 2))
    with pytest.raises(ValueError, match="floating"):
        env.step(torch.zeros(2, 1, dtype=torch.int64))
    assert len(session.step_decimations) == 1
    assert torch.equal(before, cast(torch.Tensor, env.random_state_dict()["step_decimation_generator"]))
    env.step(torch.zeros_like(raw))
    torch.testing.assert_close(task.reward_previous_actions[-1], raw)
    env.close()


def test_variable_decimation_is_seeded_shared_and_restorable() -> None:

    with torch.random.fork_rng(devices=[]):
        torch.set_rng_state(torch.Generator(device="cpu").manual_seed(123).get_state())
        expected_global = torch.rand(4)
        torch.set_rng_state(torch.Generator(device="cpu").manual_seed(123).get_state())
        env, session, _task = _variable_env(run_seed=7)
        for _ in range(512):
            env.step(torch.zeros(2, 1))
        observed_global = torch.rand(4)
        assert torch.equal(observed_global, expected_global)
    assert min(session.step_decimations) == 1
    assert max(session.step_decimations) == 7

    replay, replay_session, _replay_task = _variable_env(run_seed=7)
    for _ in range(512):
        replay.step(torch.zeros(2, 1))
    assert session.step_decimations == replay_session.step_decimations

    continuation_state = {"state": env.random_state_dict()}
    restored, restored_session, _restored_task = _variable_env(run_seed=7)
    restored.load_random_state_dict(continuation_state["state"])
    for _ in range(32):
        env.step(torch.zeros(2, 1))
        restored.step(torch.zeros(2, 1))
    assert session.step_decimations[-32:] == restored_session.step_decimations

    fixed, fixed_session, _fixed_task = _variable_env(run_seed=7, decimation=(4, 4))
    before = cast(torch.Tensor, fixed.random_state_dict()["step_decimation_generator"]).clone()
    fixed.step(torch.zeros(2, 1))
    after = cast(torch.Tensor, fixed.random_state_dict()["step_decimation_generator"])
    assert torch.equal(before, after)
    assert fixed_session.step_decimations == [4]

    env.close()
    replay.close()
    restored.close()
    fixed.close()


def test_reset_rows_observe_dt_min_as_the_completed_frame() -> None:

    session = _FakeDirectSession(_state([1.5, 0.2]), _post_reset([0.1, 0.3]))
    task = _LifecycleTask(max_episode_steps=100)
    env = KineGenDirectEnv(
        session,
        task,
        resolved_config=_resolved_config(1, physics_dt=0.005, decimation=(1, 2)),
    )
    env.step(torch.zeros(2, 1))
    env.step(torch.zeros(2, 1))
    assert task.context_transition_dts == [0.01, 0.005]
    assert len(task.observation_control_frame_dts) == 5
    initial_dt = task.observation_control_frame_dts[0]
    terminal_dt = task.observation_control_frame_dts[1]
    after_first_dt = task.observation_control_frame_dts[2]
    assert initial_dt is not None and terminal_dt is not None and after_first_dt is not None
    assert torch.equal(initial_dt, torch.tensor([0.005, 0.005]))
    assert torch.equal(terminal_dt, torch.tensor([0.01, 0.01]))
    assert torch.equal(after_first_dt, torch.tensor([0.005, 0.01]))
    env.close()


def _terrain_resolved_config(run_seed: int, *, num_levels: int) -> ResolvedRunConfig:
    config = _resolved_config(run_seed)
    return ResolvedRunConfig(
        task_id=config.task_id,
        task_version=config.task_version,
        session=config.session,
        worker=WorkerConfig(
            slot_count=2,
            run_seed=run_seed,
            terrain_config={"num_levels": num_levels},
        ),
        task=config.task,
        runner=config.runner,
        logging=config.logging,
        normalized_hash=config.normalized_hash,
    )


def test_initial_policy_state_comes_from_the_first_full_task_reset() -> None:

    session = _FakeDirectSession(
        _state([0.18, 0.18]),
        _post_reset([0.18, 0.18]),
        initial_post_reset=_post_reset([0.18, 0.18]),
    )
    session.initial = InitialState(
        {"state.value": torch.tensor([[0.049], [0.049]])},
        torch.ones(2, dtype=torch.bool),
        torch.zeros(2, dtype=torch.uint16),
        torch.zeros(2, dtype=torch.uint64),
    )

    env = KineGenDirectEnv(session, _LifecycleTask())

    assert session.events == ["initialize", "ready", "reset"]
    assert torch.equal(session.reset_masks[0], torch.ones(2, dtype=torch.bool))
    assert torch.equal(env.get_observations()["policy"], torch.full((2, 1), 0.18))


def _terrain_curriculum_manager(
    *,
    num_levels: int,
    num_envs: int,
    terrain_size_x: float = 10.0,
) -> CurriculumManager:

    return CurriculumManager(
        {
            "terrain": TerrainLevelTerm(
                num_levels=num_levels,
                num_envs=num_envs,
                terrain_size_x=terrain_size_x,
            )
        }
    )


def test_terrain_curriculum_does_not_promote_timeout_without_displacement() -> None:

    session = _FakeDirectSession(
        _state([0.2, 0.2]),
        _post_reset([0.1, 0.1]),
    )
    env = KineGenDirectEnv(
        session,
        _LifecycleTask(max_episode_steps=1),
        resolved_config=_terrain_resolved_config(0, num_levels=3),
        curriculum_manager=_terrain_curriculum_manager(num_levels=3, num_envs=2, terrain_size_x=10.0),
    )

    _observations, _rewards, _terminated, truncated, info = env.step(torch.zeros(2, 1))

    assert bool(truncated.all())
    assert torch.equal(info["terrain_level"], torch.zeros(2, dtype=torch.uint16))
    assert info["episode_metrics"]["Curriculum/terrain/next_level"] == 0.0
    terrain_levels = session.reset_terrain_levels[1]
    assert terrain_levels is not None
    assert torch.equal(terrain_levels, torch.zeros(2, dtype=torch.uint16))


def test_resampled_command_scores_only_the_next_action() -> None:

    class ChangingCommand:
        def __init__(self) -> None:
            self.velocity = torch.tensor([[0.25, 0.0, 0.0], [0.25, 0.0, 0.0]])

        def channels(self) -> Mapping[str, int]:
            return {"velocity": 3}

        def current(self) -> Mapping[str, torch.Tensor]:
            return {"velocity": self.velocity}

        def reset(self, mask: torch.Tensor, _state: Mapping[str, torch.Tensor]) -> None:
            self.velocity[mask] = torch.tensor([0.25, 0.0, 0.0])

        def note_control_dt(self, _dt: float) -> None:
            self.velocity[:, 0] = 1.0

        def update(self, _state: Mapping[str, torch.Tensor]) -> None:
            pass

    class CommandTask(_LifecycleTask):
        def __init__(self) -> None:
            super().__init__(max_episode_steps=100)
            self.use_command_source(ChangingCommand())

        def compute_rewards(self, context: StepContext, _terminations: TerminationResult) -> torch.Tensor:
            return context.transition_state["velocity"][:, 0].clone()

        def build_observations(
            self,
            raw_state: Mapping[str, torch.Tensor],
            state_valid: torch.Tensor,
            previous_policy_actions: torch.Tensor,
            control_frame_dt: torch.Tensor | None = None,
            episode_elapsed_s: torch.Tensor | None = None,
        ) -> Mapping[str, torch.Tensor]:
            del raw_state, state_valid, previous_policy_actions, control_frame_dt, episode_elapsed_s
            velocity = self.published_velocity()
            assert velocity is not None
            return {"policy": velocity[:, :1].clone()}

    curriculum = _OffsetCurriculum()
    env = KineGenDirectEnv(
        _FakeDirectSession(_state([0.2, 0.2]), _post_reset([0.1, 0.1])),
        CommandTask(),
        curriculum_manager=CurriculumManager({"probe": curriculum}),
    )
    before = env.get_observations()["policy"]
    after, rewards, _terminated, _truncated, _info = env.step(torch.zeros(2, 1))
    assert torch.equal(before, torch.full((2, 1), 0.25))
    assert torch.equal(rewards, torch.full((2,), 0.25))
    assert torch.equal(after["policy"], torch.full((2, 1), 1.0))
    assert torch.equal(curriculum.steps[0].command_velocity, torch.tensor([[0.25, 0.0], [0.25, 0.0]]))


@pytest.mark.parametrize("reset_reason", ["timeout", "termination", "fault"])
@pytest.mark.parametrize("control_dt", [0.02, 0.035])
def test_reset_command_clock_excludes_the_previous_episode_window(
    reset_reason: str,
    control_dt: float,
) -> None:

    class TimedCommand:
        def __init__(self) -> None:
            self.remaining = torch.zeros(2, dtype=torch.float64)
            self.velocity = torch.zeros(2, 3)
            self.pending_dt = 0.0

        def channels(self) -> Mapping[str, int]:
            return {"velocity": 3}

        def current(self) -> Mapping[str, torch.Tensor]:
            return {"velocity": self.velocity}

        def reset(self, mask: torch.Tensor, _state: Mapping[str, torch.Tensor]) -> None:
            self.remaining[mask] = 1.0
            self.velocity[mask, 0] += 1.0

        def note_control_dt(self, dt: float) -> None:
            self.pending_dt = dt

        def update(self, _state: Mapping[str, torch.Tensor]) -> None:
            assert torch.isfinite(_state["state.value"]).all()
            self.remaining -= self.pending_dt
            self.pending_dt = 0.0

    class CommandTask(_LifecycleTask):
        def __init__(self) -> None:
            super().__init__(max_episode_steps=100)
            self.use_command_source(TimedCommand())

        def compute_rewards(self, context: StepContext, _terminations: TerminationResult) -> torch.Tensor:
            return context.transition_state["velocity"][:, 0].clone()

        def build_observations(
            self,
            raw_state: Mapping[str, torch.Tensor],
            state_valid: torch.Tensor,
            previous_policy_actions: torch.Tensor,
            control_frame_dt: torch.Tensor | None = None,
            episode_elapsed_s: torch.Tensor | None = None,
        ) -> Mapping[str, torch.Tensor]:
            del raw_state, state_valid, previous_policy_actions, control_frame_dt, episode_elapsed_s
            velocity = self.published_velocity()
            assert velocity is not None
            return {"policy": velocity[:, :1].clone()}

    transition = _state(
        [float("nan") if reset_reason == "fault" else 1.2 if reset_reason == "termination" else 0.2, 0.2],
        faults=[1 if reset_reason == "fault" else 0, 0],
    )
    session = _FakeDirectSession(transition, _post_reset([0.1, 0.1]))
    task = CommandTask()
    env = KineGenDirectEnv(
        session,
        task,
        resolved_config=_resolved_config(0, physics_dt=control_dt),
    )
    source = cast(TimedCommand, task.command_source)
    assert source.remaining.tolist() == [1.0, 1.0]
    if reset_reason == "timeout":
        env.episode_length_buf[0] = 99

    observations, rewards, terminated, truncated, info = env.step(torch.zeros(2, 1))

    assert (terminated | truncated).tolist() == [True, False]
    assert source.remaining.tolist() == pytest.approx([1.0, 1.0 - control_dt])
    assert observations["policy"].flatten().tolist() == [2.0, 1.0]
    assert info["terminal_observation"]["policy"].flatten().tolist() == [1.0, 1.0]
    assert rewards.tolist() == [task.slot_fault_reward if reset_reason == "fault" else 1.0, 1.0]
    session.transition = _state([0.2, 0.2])
    env.step(torch.zeros(2, 1))
    assert source.remaining.tolist() == pytest.approx([1.0 - control_dt, 1.0 - 2 * control_dt])
    env.close()


@pytest.mark.parametrize("authored", [False, True])
def test_restoring_terrain_curriculum_starts_on_saved_levels(authored: bool) -> None:
    config = _terrain_resolved_config(0, num_levels=3)
    if authored:
        config = replace(
            config,
            worker=replace(
                config.worker,
                environment_id="uerl.environment.authored_terrain_atlas",
                terrain_config={},
                environment_config={"atlas.rows": 3.0, "atlas.columns": 2.0},
            ),
        )
    session = _FakeDirectSession(_state([0.2, 0.2]), _post_reset([0.1, 0.2]))
    env = KineGenDirectEnv(
        session,
        _LifecycleTask(),
        resolved_config=config,
        curriculum_manager=_terrain_curriculum_manager(num_levels=3, num_envs=2),
    )
    saved = env.curriculum_state_dict()
    saved["terrain"]["levels"] = [1, 2]

    env.load_curriculum_state_dict(saved)

    assert len(session.reset_terrain_levels) == 2
    restored_levels = session.reset_terrain_levels[-1]
    assert restored_levels is not None
    assert torch.equal(restored_levels, torch.tensor([1, 2], dtype=torch.uint16))
    assert torch.equal(env.get_observations()["policy"], torch.tensor([[0.1], [0.2]]))
    env.close()


def test_terrain_curriculum_does_not_promote_a_fall_without_displacement() -> None:
    session = _FakeDirectSession(
        _state([1.5, 1.5]),
        _post_reset([0.1, 0.1]),
    )
    env = KineGenDirectEnv(
        session,
        _OverlappingTerminationTask(max_episode_steps=1),
        resolved_config=_terrain_resolved_config(0, num_levels=2),
        curriculum_manager=_terrain_curriculum_manager(num_levels=2, num_envs=2),
    )

    _observations, _rewards, terminated, truncated, info = env.step(torch.zeros(2, 1))

    assert bool(terminated.all())
    assert bool(truncated.all())
    assert torch.equal(info["terrain_level"], torch.zeros(2, dtype=torch.uint16))
    assert info["episode_metrics"]["Curriculum/terrain/completed_episode_level"] == 0.0
    assert info["episode_metrics"]["Curriculum/terrain/next_level"] == 0.0


def test_terrain_curriculum_does_not_promote_external_truncation_without_a_horizon() -> None:
    session = _FakeDirectSession(
        _state([0.2, 0.2]),
        _post_reset([0.1, 0.1]),
    )
    env = KineGenDirectEnv(
        session,
        _OverlappingTerminationTask(max_episode_steps=0),
        resolved_config=_terrain_resolved_config(0, num_levels=2),
        curriculum_manager=_terrain_curriculum_manager(num_levels=2, num_envs=2),
    )

    _observations, _rewards, terminated, truncated, info = env.step(torch.zeros(2, 1))

    assert not bool(terminated.any())
    assert bool(truncated.all())
    assert torch.equal(info["terrain_level"], torch.zeros(2, dtype=torch.uint16))


def test_step_keeps_terminal_transition_and_sparse_reset() -> None:

    session = _FakeDirectSession(_state([1.5, 0.2]), _post_reset([0.1, 0.3]))
    task = _LifecycleTask()
    env = KineGenDirectEnv(session, task)

    actions = torch.tensor([[0.7], [0.8]])
    observations, rewards, terminated, truncated, info = env.step(actions)

    assert session.events == ["initialize", "ready", "reset", "step", "reset"]
    assert torch.equal(terminated, torch.tensor([True, False]))
    assert torch.equal(truncated, torch.tensor([False, False]))
    assert torch.equal(rewards, torch.tensor([-2.0, 1.0]))
    assert torch.equal(env.episode_length_buf, torch.tensor([0, 1]))
    assert torch.equal(info["terminal_episode_length"], torch.tensor([1, 1]))
    assert torch.equal(session.reset_masks[0], torch.ones(2, dtype=torch.bool))
    assert torch.equal(session.reset_masks[1], torch.tensor([True, False]))
    assert torch.equal(info["terminal_observation"]["policy"], torch.tensor([[1.5], [0.2]]))
    assert torch.equal(info["terminal_raw_state"]["state.value"], torch.tensor([[1.5], [0.2]]))
    assert torch.equal(observations["policy"], torch.tensor([[0.1], [0.2]]))
    assert torch.equal(task.reward_previous_actions[0], torch.zeros(2, 1))
    assert torch.equal(task.observed_previous_actions[0], torch.zeros(2, 1))
    assert torch.equal(task.observed_previous_actions[1], actions)
    assert torch.equal(task.observed_previous_actions[2], torch.tensor([[0.0], [0.8]]))
    assert task.valid_context_rows == [2]
    actions.zero_()
    env.step(actions)
    torch.testing.assert_close(task.reward_previous_actions[1], torch.tensor([[0.0], [0.8]]))
    print("[VERIFY] transition_and_post_reset_sources=PASS sparse_reset=PASS")
    print("[VERIFY] terminal_source=transition next_obs_source=post_reset")


@pytest.mark.parametrize(
    "stage", ["preprocess_actions", "step", "move_state_batch", "reset", "build_observations", "record_step_end"]
)
def test_failed_step_does_not_publish_raw_action_history(stage: str, monkeypatch: pytest.MonkeyPatch) -> None:
    from kinegen.core.direct import env as env_module
    from kinegen.core.mdp.managers import RecorderManager, RecorderTerm

    session = _FakeDirectSession(_state([0.2, 0.3]), _post_reset([0.1, 0.3]))
    task = _LifecycleTask()
    env = KineGenDirectEnv(
        session,
        task,
        include_terminal_info=False,
        recorder_manager=RecorderManager({"probe": RecorderTerm()}) if stage == "record_step_end" else None,
    )
    raw = torch.tensor([[1.4], [-0.3]])
    env.step(raw)
    previous_observation = env.get_observations()["policy"]
    session.transition = _state([1.5, 0.2])

    def fail(*args: object, **kwargs: object) -> None:
        raise RuntimeError(stage)

    hooks = {
        "preprocess_actions": task,
        "step": session,
        "move_state_batch": env_module,
        "reset": session,
        "build_observations": task,
        "record_step_end": env.recorder_manager,
    }
    with monkeypatch.context() as patch:
        patch.setattr(hooks[stage], stage, fail)
        with pytest.raises(RuntimeError, match=stage):
            env.step(torch.tensor([[0.7], [0.8]]))

    wrapper = KineGenVecEnvWrapper(env)
    session.transition = _state([0.3, 0.2])
    if stage in {"preprocess_actions", "step"}:
        torch.testing.assert_close(wrapper.get_observations()["policy"], previous_observation)
        env.step(torch.zeros_like(raw))
        torch.testing.assert_close(task.reward_previous_actions[-1], raw)
    else:
        if stage in {"build_observations", "record_step_end"}:
            assert session.reset_masks[-1].tolist() == [True, False]
            assert env.episode_length_buf.tolist() == [0, 2]
        next_actions = torch.tensor([[0.3], [0.2]])
        events = session.events.copy()
        for client in (env, wrapper):
            with pytest.raises(SessionError, match=r"reset\(\)"):
                client.get_observations()
            with pytest.raises(SessionError, match=r"reset\(\)"):
                client.step(next_actions)
        assert session.events == events

        session.post_reset = _post_reset([0.4, 0.5], episode_index=[2, 1])
        observations, _ = wrapper.reset()
        assert session.reset_masks[-1].tolist() == [True, True]
        assert env.episode_length_buf.tolist() == [0, 0]
        torch.testing.assert_close(observations["policy"], torch.tensor([[0.4], [0.5]]))
        torch.testing.assert_close(wrapper.get_observations()["policy"], observations["policy"])
        wrapper.step(next_actions)
        torch.testing.assert_close(task.reward_previous_actions[-1], torch.zeros_like(raw))
        wrapper.step(torch.zeros_like(raw))
        torch.testing.assert_close(task.reward_previous_actions[-1], next_actions)
    env.close()


@pytest.mark.parametrize("stage", ["build_observations", "record_post_reset"])
def test_incomplete_full_reset_cannot_reenable_step(stage: str, monkeypatch: pytest.MonkeyPatch) -> None:
    from kinegen.core.mdp.managers import RecorderManager, RecorderTerm

    session = _FakeDirectSession(_state([0.2, 0.3]), _post_reset([0.1, 0.3]))
    task = _LifecycleTask()
    env = KineGenDirectEnv(session, task, recorder_manager=RecorderManager({"probe": RecorderTerm()}))
    actions = torch.tensor([[1.4], [-0.3]])
    env.step(actions)

    def fail(*args: object, **kwargs: object) -> None:
        raise RuntimeError(stage)

    with monkeypatch.context() as patch:
        patch.setattr(task if stage == "build_observations" else env.recorder_manager, stage, fail)
        for _ in range(2):
            with pytest.raises(RuntimeError, match=stage):
                env.reset()
            with pytest.raises(SessionError, match=r"reset\(\)"):
                env.get_observations()
            with pytest.raises(SessionError, match=r"reset\(\)"):
                env.step(actions)
    assert session.events.count("step") == 1
    env.reset()
    env.step(actions)
    torch.testing.assert_close(task.reward_previous_actions[-1], torch.zeros_like(actions))
    env.close()


def test_policy_trace_distinguishes_input_transition_and_post_reset_state() -> None:

    session = _FakeDirectSession(
        _state([1.5]),
        _post_reset([0.1], episode_index=[1]),
        initial_post_reset=_post_reset([0.4], episode_index=[0]),
    )
    config = _resolved_config(7, physics_dt=0.005, decimation=(2, 2))
    config = replace(config, worker=replace(config.worker, slot_count=1))
    captured: list[Mapping[str, object]] = []
    env = KineGenDirectEnv(
        session,
        _LifecycleTask(),
        resolved_config=config,
        step_trace_callback=captured.append,
    )

    observations, rewards, terminated, truncated, _info = env.step(torch.tensor([[0.7]]))

    assert rewards.tolist() == [-2.0]
    assert terminated.tolist() == [True]
    assert truncated.tolist() == [False]
    assert observations["policy"][0, 0].item() == pytest.approx(0.1)
    assert len(captured) == 1
    row = captured[0]
    assert row["phase"] == "post_reset_input"
    assert row["episode_index"] == 0
    assert row["episode_step"] == 0
    assert row["clocks"] == {
        "physics_dt_s": 0.005,
        "input_observation_dt_s": pytest.approx(0.01),
        "step_decimation": 2,
        "transition_dt_s": pytest.approx(0.01),
        "input_episode_elapsed_s": 0.0,
        "transition_episode_elapsed_s": pytest.approx(0.01),
    }
    input_row = row["input"]
    assert isinstance(input_row, Mapping)
    assert input_row["raw_state"]["state.value"] == pytest.approx([0.4])
    assert input_row["state_valid"] is True
    assert input_row["fault_code"] == 0
    assert input_row["observation_groups"]["policy"] == pytest.approx([0.4])
    assert input_row["previous_action"] == [0.0]
    assert input_row["commands"] == {}
    action_row = row["action"]
    assert isinstance(action_row, Mapping)
    assert action_row["policy_action"] == pytest.approx([0.7])
    assert action_row["physical_commands"]["cmd.force"] == pytest.approx([0.7])
    transition_row = row["transition"]
    assert isinstance(transition_row, Mapping)
    transition_state = transition_row["raw_state"]
    assert isinstance(transition_state, Mapping)
    transition_observations = transition_row["observation_groups"]
    assert isinstance(transition_observations, Mapping)
    assert transition_state["state.value"] == pytest.approx([1.5])
    assert transition_observations["policy"] == pytest.approx([1.5])
    assert transition_row["terminated"] is True
    reset_row = row["reset"]
    assert isinstance(reset_row, Mapping)
    assert reset_row["raw_state"]["state.value"] == pytest.approx([0.1])
    assert reset_row["observation_groups"]["policy"] == pytest.approx([0.1])
    assert reset_row["episode_index"] == 1
    env.close()


def test_curriculum_manager_transforms_task_state_and_updates_before_sparse_reset() -> None:
    session = _FakeDirectSession(_state([0.6, 0.2]), _post_reset([0.1, 0.3]))
    term = _OffsetCurriculum()
    env = KineGenDirectEnv(
        session,
        _LifecycleTask(),
        curriculum_manager=CurriculumManager({"offset": term}),
    )

    initial = env.get_observations()
    observations, _rewards, terminated, _truncated, info = env.step(torch.zeros(2, 1))

    assert torch.equal(initial["policy"], torch.full((2, 1), 0.5))
    assert torch.equal(terminated, torch.tensor([True, False]))
    assert torch.equal(term.steps[0].transition_state["state.value"], torch.tensor([[0.6], [0.2]]))
    assert torch.equal(term.resets[0], torch.tensor([True, True]))
    assert torch.equal(term.resets[1], torch.tensor([True, False]))
    assert torch.equal(observations["policy"], torch.tensor([[0.6], [0.7]]))
    assert info["episode_metrics"]["Curriculum/offset/completed"].item() == 1.0


def test_fault_rows_are_not_sent_to_task_math() -> None:

    session = _FakeDirectSession(
        _state([99.0, 0.2], valid=[False, True], faults=[9, 0]),
        _post_reset([0.0, 0.2]),
    )
    task = _LifecycleTask()
    env = KineGenDirectEnv(session, task)

    _observations, rewards, terminated, truncated, info = env.step(torch.zeros(2, 1))

    assert torch.equal(rewards, torch.tensor([-7.0, 1.0]))
    assert torch.equal(terminated, torch.tensor([True, False]))
    assert not bool(truncated.any())
    assert task.valid_context_rows == [1]
    assert torch.equal(info["terminal_observation_valid"], torch.tensor([False, True]))
    assert torch.equal(info["terminal_raw_state"]["state.value"], torch.tensor([[99.0], [0.2]]))
    assert torch.equal(info["slot_fault_code"], torch.tensor([9, 0], dtype=torch.uint16))
    print("[VERIFY] fault_rows=isolated reward=fault terminated=true")


def test_rewards_use_pre_reset_transition_values() -> None:

    session = _FakeDirectSession(_state([1.5, 0.2]), _post_reset([0.1, 0.3]))
    task = _LifecycleTask()
    env = KineGenDirectEnv(session, task)

    _obs, rewards, terminated, _truncated, _info = env.step(torch.zeros(2, 1))

    assert torch.equal(task.reward_transition_values[0], torch.tensor([1.5, 0.2]))
    assert torch.equal(rewards, torch.tensor([-2.0, 1.0]))
    assert torch.equal(terminated, torch.tensor([True, False]))


def test_episode_reward_metrics_are_collected_before_sparse_reset() -> None:
    class LoggedTask(_LifecycleTask):
        def __init__(self) -> None:
            super().__init__()
            self.episode_total = torch.zeros(2)

        def compute_rewards(self, context: StepContext, terminations: TerminationResult) -> torch.Tensor:
            reward = super().compute_rewards(context, terminations)
            assert context.slot_ids is not None
            self.episode_total[context.slot_ids] += reward
            return reward

        def episode_reward_log(self, reset_mask: torch.Tensor) -> dict[str, float]:
            assert torch.equal(reset_mask, torch.tensor([True, False]))
            return {"Episode_Reward/track": float(self.episode_total[reset_mask].sum())}

        def on_reset(self, reset_mask: torch.Tensor, post_reset_values: Mapping[str, torch.Tensor]) -> None:
            self.episode_total[reset_mask] = 0.0
            super().on_reset(reset_mask, post_reset_values)

    env = KineGenDirectEnv(
        _FakeDirectSession(_state([1.5, 0.2]), _post_reset([0.1, 0.2])),
        LoggedTask(),
    )
    _obs, _rewards, _terminated, _truncated, info = env.step(torch.zeros(2, 1))
    assert info["episode_metrics"]["Episode_Reward/track"] == -2.0


class _TimedLifecycleTask(_LifecycleTask):
    def __init__(self, *, max_seconds: float, terminate_threshold: float | None = None) -> None:
        super().__init__(max_episode_steps=0)
        self._max_seconds = max_seconds
        self._terminate_threshold = terminate_threshold

    def compute_terminations(self, context: StepContext) -> TerminationResult:
        terminated = (
            context.transition_state["state.value"].flatten() >= self._terminate_threshold
            if self._terminate_threshold is not None
            else torch.zeros_like(context.episode_steps, dtype=torch.bool)
        )
        return TerminationResult(terminated, time_out_seconds(context, max_seconds=self._max_seconds))


def test_duration_timeout_preserves_surviving_slot_time() -> None:

    session = _FakeDirectSession(_state([1.5, 0.2]), _post_reset([0.1, 0.2]))
    env = KineGenDirectEnv(
        session,
        _TimedLifecycleTask(max_seconds=0.03, terminate_threshold=1.0),
        resolved_config=_resolved_config(0, physics_dt=0.01),
    )
    _, _, terminated, truncated, _ = env.step(torch.zeros(2, 1))
    assert terminated.tolist() == [True, False]
    assert truncated.tolist() == [False, False]

    session.transition = _state([0.2, 0.2])
    _, _, _, truncated, _ = env.step(torch.zeros(2, 1))
    assert truncated.tolist() == [False, False]
    _, _, _, truncated, _ = env.step(torch.zeros(2, 1))
    assert truncated.tolist() == [False, True]


def test_twenty_second_timeout_hits_exact_solver_boundary() -> None:

    session = _FakeDirectSession(_state([0.2, 0.2]), _post_reset([0.1, 0.1]))
    env = KineGenDirectEnv(
        session,
        _TimedLifecycleTask(max_seconds=20.0),
        resolved_config=_resolved_config(0, physics_dt=0.005, decimation=(4, 4)),
    )
    for _ in range(999):
        _, _, _, truncated, _ = env.step(torch.zeros(2, 1))
        assert not bool(truncated.any())
    _, _, _, truncated, _ = env.step(torch.zeros(2, 1))
    assert truncated.tolist() == [True, True]


def test_random_initial_length_staggers_simulated_time_timeouts() -> None:

    slots = 64
    task = _TimedLifecycleTask(max_seconds=20.0)
    task.config = replace(task.config, max_episode_duration_s=20.0)
    env = KineGenDirectEnv(
        _FakeDirectSession(_state([0.2] * slots), _post_reset([0.1] * slots)),
        task,
        resolved_config=_resolved_config(0, physics_dt=0.005, decimation=(1, 7)),
    )
    wrapper = KineGenVecEnvWrapper(env)
    with torch.random.fork_rng(devices=[]):
        torch.set_rng_state(torch.Generator(device="cpu").manual_seed(0).get_state())
        wrapper.episode_length_buf = torch.randint_like(
            wrapper.episode_length_buf, high=int(wrapper.max_episode_length)
        )

    first_timeout_step = torch.full((slots,), -1)
    first_length = torch.full((slots,), -1)
    step = 0
    while bool((first_timeout_step < 0).any()):
        step += 1
        assert step <= 4000
        _, _, _, truncated, info = env.step(torch.zeros(slots, 1))
        first = truncated & (first_timeout_step < 0)
        first_timeout_step[first] = step
        first_length[first] = info["terminal_episode_length"][first]

    assert wrapper.max_episode_length == 4000
    assert torch.equal(first_length, first_timeout_step)
    assert len(set(first_timeout_step.tolist())) > slots // 2
    assert int(first_timeout_step.max() - first_timeout_step.min()) > 500
    env.close()


def test_fault_rows_are_compacted_out_of_task_math() -> None:

    session = _FakeDirectSession(
        _state([99.0, 0.2], valid=[False, True], faults=[9, 0]),
        _post_reset([0.0, 0.2]),
    )
    task = _LifecycleTask(slot_fault_reward=-7.0)
    env = KineGenDirectEnv(session, task)

    _obs, rewards, terminated, _truncated, info = env.step(torch.zeros(2, 1))

    assert task.valid_context_rows == [1]
    assert len(task.reward_transition_values) == 1
    assert task.reward_transition_values[0].numel() == 1
    assert torch.equal(task.reward_transition_values[0], torch.tensor([0.2]))
    assert float(rewards[0].item()) == pytest.approx(-7.0)
    assert torch.equal(terminated, torch.tensor([True, False]))


def test_terminal_observation_backfill_uses_previous_valid_frame() -> None:

    session = _FakeDirectSession(
        _state([99.0, 0.2], valid=[False, True], faults=[9, 0]),
        _post_reset([0.0, 0.2]),
    )
    task = _LifecycleTask()
    env = KineGenDirectEnv(session, task)
    initial = env.get_observations()

    _obs, _rewards, _terminated, _truncated, info = env.step(torch.zeros(2, 1))

    assert torch.equal(info["terminal_raw_state"]["state.value"], torch.tensor([[99.0], [0.2]]))
    assert torch.equal(
        info["terminal_observation"]["policy"][0],
        initial["policy"][0],
    )
    assert not torch.equal(info["terminal_observation"]["policy"][0], torch.tensor([99.0]))


def test_mixed_slots_cover_termination_timeout_and_fault() -> None:

    session = _FakeDirectSession(
        _state([1.5, 0.2, 0.2, 0.2], valid=[True, True, False, True], faults=[0, 0, 9, 0]),
        _post_reset([0.1, 0.2, 0.3, 0.4], episode_index=[1, 0, 1, 0]),
    )
    task = _LifecycleTask(max_episode_steps=2)
    env = KineGenDirectEnv(session, task)

    _first_obs, first_rewards, first_terminated, first_truncated, _first_info = env.step(torch.zeros(4, 1))
    _second_obs, second_rewards, second_terminated, second_truncated, _second_info = env.step(torch.zeros(4, 1))

    assert torch.equal(first_rewards, torch.tensor([-2.0, 1.0, -7.0, 1.0]))
    assert torch.equal(first_terminated, torch.tensor([True, False, True, False]))
    assert not bool(first_truncated.any())
    assert torch.equal(session.reset_masks[0], torch.ones(4, dtype=torch.bool))
    assert torch.equal(session.reset_masks[1], torch.tensor([True, False, True, False]))
    assert torch.equal(second_rewards, torch.tensor([-2.0, 1.0, -7.0, 1.0]))
    assert torch.equal(second_terminated, torch.tensor([True, False, True, False]))
    assert torch.equal(second_truncated, torch.tensor([False, True, False, True]))
    assert torch.equal(session.reset_masks[2], torch.ones(4, dtype=torch.bool))
    assert task.valid_context_rows == [3, 3]
    print("[VERIFY] mixed_termination_timeout_fault=sparse_reset=PASS")


def test_reset_all_slots_zeroes_counter_and_close_is_idempotent() -> None:

    session = _FakeDirectSession(_state([0.0, 0.0]), _post_reset([0.1, 0.2]))
    resolved_config = _resolved_config(run_seed=123)
    env = KineGenDirectEnv(session, _LifecycleTask(), resolved_config=resolved_config)

    env.episode_length_buf[:] = 4
    run_seed_before = env.resolved_config.worker.run_seed if env.resolved_config is not None else None
    _observations, info = env.reset(seed=987)
    env.close()
    env.close()

    assert len(session.reset_masks) == 2
    assert torch.equal(session.reset_masks[0], torch.tensor([True, True]))
    assert torch.equal(session.reset_masks[1], torch.tensor([True, True]))
    assert torch.equal(env.episode_length_buf, torch.zeros(2, dtype=torch.long))
    assert torch.equal(info["episode_index"], torch.tensor([1, 0], dtype=torch.uint64))
    assert env.resolved_config is not None
    assert env.resolved_config.worker.run_seed == run_seed_before == 123
    assert session.close_calls == 1
    print("[VERIFY] reset_calls=1 episode_steps=0 seed_unchanged=true")


def test_initialization_failure_closes_session() -> None:

    class FailingSession:
        num_slots = 1
        close_calls = 0
        descriptor: Mapping[str, Any] = {}

        @property
        def last_step_timing(self) -> Mapping[str, float]:
            return {}

        @property
        def last_reset_timing(self) -> Mapping[str, float]:
            return {}

        def initialize_with_robot_spec(
            self,
            schema: SessionSchema,
            bind_robot_spec: Callable[[RobotSpec, ObservationShapeTable], SessionSchema],
        ) -> InitialState:

            del schema, bind_robot_spec
            raise RuntimeError("initialize failed")

        def acknowledge_ready(self) -> None:

            raise AssertionError("ready must not run")

        def step(self, command: PhysicalCommandBatch, step_decimation: int | None = None) -> TransitionState:

            del command, step_decimation
            raise AssertionError("step must not run")

        def reset(
            self,
            reset_mask: torch.Tensor,
            terrain_levels: torch.Tensor | None = None,
            reset_values: torch.Tensor | None = None,
        ) -> PostResetState:

            del reset_mask, terrain_levels, reset_values
            raise AssertionError("reset must not run")

        def apply_event(self, effect: EventEffect) -> Mapping[str, Any]:

            del effect
            raise AssertionError("event must not run")

        def close(self, reason: str = "session_close") -> None:

            self.close_calls += 1

    session = FailingSession()
    with pytest.raises(RuntimeError, match="initialize failed"):
        KineGenDirectEnv(session, _LifecycleTask())

    assert session.close_calls == 1
    print("[VERIFY] ready_before_reset=true init_failure_close=1")


def test_ready_failure_closes_session() -> None:

    class ReadyFailingSession(_FakeDirectSession):
        def acknowledge_ready(self) -> None:

            raise RuntimeError("ready failed")

    session = ReadyFailingSession(_state([0.0, 0.0]), _post_reset([0.0, 0.0]))
    with pytest.raises(RuntimeError, match="ready failed"):
        KineGenDirectEnv(session, _LifecycleTask())

    assert session.close_calls == 1
    print("[VERIFY] ready_failure_close=1 step_blocked=true")


def test_startup_event_randomizes_terrain_levels_before_first_reset() -> None:

    from kinegen.core.config.robot import ConstraintFrame, JointTopology, RobotSpec, RobotTopology
    from kinegen.core.mdp.lib.events import randomize_initial_terrain_levels
    from kinegen.core.mdp.managers.event import EventManager
    from kinegen.core.mdp.terms import EventCfg, EventTermCfg

    frame = ConstraintFrame((0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0))
    topology = RobotTopology(
        body_names=("base", "cart", "pole"),
        body_motion_types=("kinematic", "simulated", "simulated"),
        root_body_index=0,
        fixed_base=True,
        joints=(
            JointTopology("cart", 0, 1, 1, "linear_x", "prismatic", "m", None, None, frame, frame, 0.0),
            JointTopology("pole", 1, 2, 1, "twist", "revolute", "rad", -3.14, 3.14, frame, frame, 0.0),
        ),
    )
    spec = RobotSpec(actuators=(), observations=(), reset=(), body_names=topology.body_names, topology=topology)
    generator = torch.Generator(device="cpu")
    generator.manual_seed(11)
    events = EventManager(
        EventCfg(
            terms={
                "boot_levels": EventTermCfg(
                    func=randomize_initial_terrain_levels,
                    mode="startup",
                    params={"num_levels": 8},
                )
            }
        ),
        spec,
        batch_size=2,
        device="cpu",
        generator=generator,
    )
    session = _FakeDirectSession(_state([0.2, 0.2]), _post_reset([0.1, 0.1]))
    env = KineGenDirectEnv(
        session,
        _LifecycleTask(),
        resolved_config=_terrain_resolved_config(0, num_levels=8),
        event_manager=events,
    )

    assert session.events == ["initialize", "ready", "reset"]
    first_levels = session.reset_terrain_levels[0]
    assert first_levels is not None
    assert first_levels.shape == (2,)
    levels_i = first_levels.to(dtype=torch.int64)
    assert bool((levels_i >= 0).all() and (levels_i < 8).all())
    env.close()


def test_startup_event_effect_is_flushed_before_first_reset() -> None:

    from kinegen.core.config.robot import RobotSpec, RobotTopology
    from kinegen.core.mdp.lib.events import push_root
    from kinegen.core.mdp.managers.event import EventManager
    from kinegen.core.mdp.terms import EventCfg, EventTermCfg

    spec = RobotSpec(
        actuators=(),
        observations=(),
        reset=(),
        body_names=("root",),
        topology=RobotTopology(("root",), ("simulated",), 0, False, ()),
    )
    generator = torch.Generator(device="cpu")
    generator.manual_seed(13)
    events = EventManager(
        EventCfg(
            terms={
                "push": EventTermCfg(
                    func=push_root,
                    mode="startup",
                    params={"velocity_range_mps": (0.25, 0.25)},
                )
            }
        ),
        spec,
        batch_size=2,
        device="cpu",
        generator=generator,
    )
    session = _FakeDirectSession(_state([0.2, 0.2]), _post_reset([0.1, 0.1]))
    env = KineGenDirectEnv(session, _LifecycleTask(), event_manager=events)

    assert session.events == ["initialize", "ready", "event:root_push", "reset"]
    assert [effect.kind for effect in session.applied_events] == ["root_push"]
    assert torch.equal(session.applied_events[0].values, torch.full((2, 3), 0.25))
    env.close()


def test_interval_event_reaches_session_after_sparse_reset() -> None:

    from kinegen.core.config.robot import RobotTopology
    from kinegen.core.mdp.lib.events import push_root
    from kinegen.core.mdp.managers.event import EventManager
    from kinegen.core.mdp.terms import EventCfg, EventTermCfg

    spec = RobotSpec(
        actuators=(),
        observations=(),
        reset=(),
        body_names=("root",),
        topology=RobotTopology(("root",), ("simulated",), 0, False, ()),
    )
    generator = torch.Generator(device="cpu")
    generator.manual_seed(13)
    events = EventManager(
        EventCfg(
            terms={
                "push": EventTermCfg(
                    func=push_root,
                    mode="interval",
                    interval_range_s=(0.001, 0.001),
                    params={"velocity_range_mps": (0.25, 0.25)},
                )
            }
        ),
        spec,
        batch_size=2,
        device="cpu",
        generator=generator,
    )
    session = _FakeDirectSession(_state([1.5, 0.2]), _post_reset([0.1, 0.2]))
    env = KineGenDirectEnv(session, _LifecycleTask(), event_manager=events)
    env.step(torch.zeros(2, 1))

    assert session.events == ["initialize", "ready", "reset", "step", "reset", "event:root_push"]
    assert torch.equal(session.applied_events[0].mask, torch.tensor([True, True]))
    env.close()


def test_event_manager_factory_binds_after_reflection_and_before_startup() -> None:

    from kinegen.core.config.robot import RobotSpec, RobotTopology
    from kinegen.core.mdp.lib.events import push_root
    from kinegen.core.mdp.managers.event import EventManager
    from kinegen.core.mdp.terms import EventCfg, EventTermCfg

    spec = RobotSpec(
        actuators=(),
        observations=(),
        reset=(),
        body_names=("root",),
        topology=RobotTopology(("root",), ("simulated",), 0, False, ()),
    )

    class FactorySession(_FakeDirectSession):
        def initialize_with_robot_spec(
            self,
            schema: SessionSchema,
            bind_robot_spec: Callable[[RobotSpec, ObservationShapeTable], SessionSchema],
        ) -> InitialState:
            del schema
            self._record("initialize")
            self.descriptor = {"available_state_schema": []}
            bind_robot_spec(spec, ObservationShapeTable({}))
            return self.initial

    factory_specs: list[RobotSpec] = []

    def build_events(bound_spec: RobotSpec) -> EventManager:
        factory_specs.append(bound_spec)
        generator = torch.Generator(device="cpu")
        generator.manual_seed(13)
        return EventManager(
            EventCfg(
                terms={
                    "push": EventTermCfg(
                        func=push_root,
                        mode="startup",
                        params={"velocity_range_mps": (0.25, 0.25)},
                    )
                }
            ),
            bound_spec,
            batch_size=2,
            device="cpu",
            generator=generator,
        )

    session = FactorySession(_state([0.2, 0.2]), _post_reset([0.1, 0.1]))
    env = KineGenDirectEnv(session, _LifecycleTask(), event_manager_factory=build_events)

    assert factory_specs == [spec]
    assert session.events == ["initialize", "ready", "event:root_push", "reset"]
    env.close()


def test_all_slot_debug_preserves_sparse_reset_and_terminal_state(tmp_path: Any) -> None:
    import yaml

    from kinegen.training.debug_audit import decode
    from kinegen.training.debug_trace import TrainingDebugRecorder

    recorder = TrainingDebugRecorder(tmp_path / "steps.yaml", max_steps=1, metadata={})
    session = _FakeDirectSession(_state([1.5, 0.2]), _post_reset([0.1, 0.3]))
    env = KineGenDirectEnv(session, _LifecycleTask(), training_debug=recorder)
    observations, rewards, terminated, truncated, _ = env.step(torch.tensor([[0.7], [0.8]]))
    recorder.close(complete=True)
    rows = {r["kind"]: decode(r["values"]) for r in yaml.safe_load_all(recorder.path.read_text()) if "values" in r}
    transition = rows["environment_transition"]
    output = rows["environment_output"]
    assert transition["slot_ids"].tolist() == [0, 1]
    assert transition["raw_state"]["state.value"].flatten().tolist() == pytest.approx([1.5, 0.2])
    assert transition["rewards"].tolist() == [-2.0, 1.0]
    assert output["reset_mask"].tolist() == [True, False]
    assert output["raw_state"]["state.value"].flatten().tolist() == pytest.approx([0.1, 0.2])
    assert output["previous_policy_actions"].flatten().tolist() == pytest.approx([0.0, 0.8])
    torch.testing.assert_close(observations["policy"], torch.tensor([[0.1], [0.2]]))
    torch.testing.assert_close(rewards, torch.tensor([-2.0, 1.0]))
    assert terminated.tolist() == [True, False]
    assert truncated.tolist() == [False, False]


@pytest.mark.parametrize("faulted", [False, True])
def test_all_slot_trace_audits_real_ppo_with_terminal_and_timeout(tmp_path: Any, faulted: bool) -> None:
    import yaml
    from rsl_rl.models import MLPModel
    from rsl_rl.storage import RolloutStorage

    from kinegen.training.debug_audit import audit_training_trace
    from kinegen.training.debug_trace import TrainingDebugRecorder
    from kinegen.training.rsl_rl.debug_ppo import DebugTimeAwarePPO

    torch.manual_seed(4)
    path = tmp_path / "full.yaml"
    recorder = TrainingDebugRecorder(path, max_steps=3, metadata={})
    transition_state = _state([1.5, 0.2], valid=[not faulted, True], faults=[9 if faulted else 0, 0])
    env = KineGenDirectEnv(
        _FakeDirectSession(transition_state, _post_reset([0.1, 0.3])), _LifecycleTask(), training_debug=recorder
    )
    wrapper = KineGenVecEnvWrapper(env)
    obs = wrapper.get_observations()
    groups = {"actor": ["policy"], "critic": ["policy"]}
    actor = MLPModel(
        obs,
        groups,
        "actor",
        1,
        hidden_dims=[4],
        obs_normalization=True,
        distribution_cfg={"class_name": "rsl_rl.modules.distribution:GaussianDistribution", "init_std": 0.3},
    )
    critic = MLPModel(obs, groups, "critic", 1, hidden_dims=[4], obs_normalization=True)
    alg = DebugTimeAwarePPO(
        actor,
        critic,
        RolloutStorage("rl", 2, 3, obs, [1], "cpu"),
        reference_dt_s=0.02,
        num_learning_epochs=1,
        num_mini_batches=1,
    )
    alg.configure_debug(recorder)
    with torch.inference_mode():
        for _ in range(3):
            actions = alg.act(obs)
            obs, rewards, dones, extras = wrapper.step(actions)
            alg.process_env_step(obs, rewards, dones, extras)
        alg.compute_returns(obs)
    alg.update()
    recorder.close(complete=True)
    assert audit_training_trace(path) == {
        "control_steps": 3,
        "rollouts": 1,
        "updates": 1,
        "action_plan_checks": 0,
        "reward_decomposition_checks": 0,
    }
    records = list(yaml.safe_load_all(path.read_text()))
    transition = next(r for r in records if r["kind"] == "ppo_transition")
    transition["values"]["stored_actions"]["data"].reverse()
    broken = tmp_path / "shuffled.yaml"
    broken.write_text(yaml.safe_dump_all(records), encoding="utf-8")
    with pytest.raises(ValueError, match="stored policy actions"):
        audit_training_trace(broken)


def test_direct_env_custom_recorder_manager_and_isaac_lab_properties() -> None:

    from kinegen.core.direct.recorders import StepEndRecord, StepPostRecord, StepPreRecord
    from kinegen.core.mdp.managers import RecorderManager, RecorderTerm

    events: list[str] = []

    class _HookRecorder(RecorderTerm[StepPreRecord, StepPostRecord, StepEndRecord]):
        def record_pre_step(self, data: object = None) -> None:
            assert data is not None
            events.append("pre_step")

        def record_post_step(self, data: object = None) -> None:
            assert data is not None
            events.append("post_step")

        def record_pre_reset(self, mask: torch.Tensor, data: object = None) -> None:
            del mask, data
            events.append("pre_reset")

        def record_post_reset(self, mask: torch.Tensor, data: object = None) -> None:
            del mask, data
            events.append("post_reset")

        def record_step_end(self, data: StepEndRecord | None = None) -> None:
            assert data is not None
            torch.testing.assert_close(data.previous_policy_actions, torch.tensor([[0.0], [1.4]]))
            events.append("step_end")

        def close(self) -> None:
            events.append("close")

    session = _FakeDirectSession(_state([1.5, 0.2]), _post_reset([0.1, 0.3]))
    task = _LifecycleTask(max_episode_steps=25)
    recorder = RecorderManager({"hooks": _HookRecorder()})
    env = KineGenDirectEnv(session, task, recorder_manager=recorder)

    assert env.recorder_manager is recorder
    assert env.step_dt == pytest.approx(env.min_control_dt)
    assert env.max_episode_length == 25
    assert env.max_episode_length_s is None
    assert events == ["pre_reset", "post_reset"]

    events.clear()
    env.step(torch.tensor([[-0.3], [1.4]]))
    assert events == ["pre_step", "post_step", "pre_reset", "post_reset", "step_end"]

    env.close()
    assert events[-1] == "close"


def test_include_terminal_info_skips_double_observation_computation_when_no_reset() -> None:

    session = _FakeDirectSession(_state([0.2, 0.3]), _post_reset([0.1, 0.4]))
    task = _LifecycleTask(max_episode_steps=10)
    env = KineGenDirectEnv(session, task, include_terminal_info=True)
    assert len(task.observed_previous_actions) == 1

    obs_no_reset, _rew, terminated, truncated, info_no_reset = env.step(torch.tensor([[0.5], [-0.5]]))
    assert not bool((terminated | truncated).any())
    assert len(task.observed_previous_actions) == 2
    assert torch.equal(obs_no_reset["policy"], torch.tensor([[0.2], [0.3]]))
    assert torch.equal(info_no_reset["terminal_observation"]["policy"], torch.tensor([[0.2], [0.3]]))
    assert torch.equal(info_no_reset["terminal_raw_state"]["state.value"], torch.tensor([[0.2], [0.3]]))

    obs_no_reset["policy"].fill_(-9.0)
    assert torch.equal(info_no_reset["terminal_observation"]["policy"], torch.tensor([[0.2], [0.3]]))
    assert torch.equal(env.get_observations()["policy"], torch.tensor([[0.2], [0.3]]))

    session.transition = _state([1.5, 0.2])
    obs_reset, _rew, terminated, truncated, info_reset = env.step(torch.tensor([[0.25], [0.75]]))
    assert bool((terminated | truncated).any())
    assert len(task.observed_previous_actions) == 4
    assert torch.equal(info_reset["terminal_observation"]["policy"], torch.tensor([[1.5], [0.2]]))
    assert torch.equal(obs_reset["policy"], torch.tensor([[0.1], [0.2]]))

    env.close()


def test_include_terminal_info_preserves_transition_command_when_command_resamples() -> None:

    class _ResamplingCommand:
        def __init__(self) -> None:
            self.velocity = torch.tensor([[0.25, 0.0, 0.0], [0.25, 0.0, 0.0]])
            self.should_resample = False

        def channels(self) -> Mapping[str, int]:
            return {"velocity": 3}

        def current(self) -> Mapping[str, torch.Tensor]:
            return {"velocity": self.velocity}

        def reset(self, mask: torch.Tensor, _state: Mapping[str, torch.Tensor]) -> None:
            self.velocity[mask] = torch.tensor([0.25, 0.0, 0.0])

        def note_control_dt(self, _dt: float) -> None:
            if self.should_resample:
                self.velocity[:, 0] = 1.0

        def update(self, _state: Mapping[str, torch.Tensor]) -> None:
            pass

    class _CountingCommandTask(_LifecycleTask):
        def __init__(self, command: _ResamplingCommand) -> None:
            super().__init__(max_episode_steps=100)
            self.build_obs_calls = 0
            self.use_command_source(command)

        def build_observations(
            self,
            raw_state: Mapping[str, torch.Tensor],
            state_valid: torch.Tensor,
            previous_policy_actions: torch.Tensor,
            control_frame_dt: torch.Tensor | None = None,
            episode_elapsed_s: torch.Tensor | None = None,
        ) -> Mapping[str, torch.Tensor]:
            del raw_state, state_valid, previous_policy_actions, control_frame_dt, episode_elapsed_s
            self.build_obs_calls += 1
            velocity = self.published_velocity()
            assert velocity is not None
            return {"policy": velocity[:, :1].clone()}

    command = _ResamplingCommand()
    task = _CountingCommandTask(command)
    env = KineGenDirectEnv(
        _FakeDirectSession(_state([0.2, 0.2]), _post_reset([0.1, 0.1])),
        task,
        include_terminal_info=True,
    )
    assert task.build_obs_calls == 1

    obs_same, _rew, term_same, trunc_same, info_same = env.step(torch.zeros(2, 1))
    assert not bool((term_same | trunc_same).any())
    assert task.build_obs_calls == 2
    assert torch.equal(obs_same["policy"], torch.full((2, 1), 0.25))
    assert torch.equal(info_same["terminal_observation"]["policy"], torch.full((2, 1), 0.25))
    obs_same["policy"].fill_(-9.0)
    assert torch.equal(info_same["terminal_observation"]["policy"], torch.full((2, 1), 0.25))

    command.should_resample = True
    obs_resampled, _rew, term_res, trunc_res, info_res = env.step(torch.zeros(2, 1))
    assert not bool((term_res | trunc_res).any())
    assert task.build_obs_calls == 4
    assert torch.equal(info_res["terminal_observation"]["policy"], torch.full((2, 1), 0.25))
    assert torch.equal(obs_resampled["policy"], torch.full((2, 1), 1.0))

    env.close()


def test_include_terminal_info_recomputes_when_non_velocity_command_channel_updates() -> None:

    class _Pose2dChannelCommand:
        def __init__(self) -> None:
            self.pose_2d = torch.tensor([[2.0, 0.0, 0.0], [2.0, 0.0, 0.0]])

        def channels(self) -> Mapping[str, int]:
            return {"pose_2d": 3}

        def current(self) -> Mapping[str, torch.Tensor]:
            return {"pose_2d": self.pose_2d}

        def reset(self, mask: torch.Tensor, _state: Mapping[str, torch.Tensor]) -> None:
            self.pose_2d[mask] = torch.tensor([2.0, 0.0, 0.0])

        def update(self, state: Mapping[str, torch.Tensor]) -> None:
            self.pose_2d[:, 0] = 2.0 - state["state.value"][:, 0]

    class _PoseTask(_LifecycleTask):
        def __init__(self, command: _Pose2dChannelCommand) -> None:
            super().__init__(max_episode_steps=100)
            self.use_command_source(command)

        def build_observations(
            self,
            raw_state: Mapping[str, torch.Tensor],
            state_valid: torch.Tensor,
            previous_policy_actions: torch.Tensor,
            control_frame_dt: torch.Tensor | None = None,
            episode_elapsed_s: torch.Tensor | None = None,
        ) -> Mapping[str, torch.Tensor]:
            del raw_state, state_valid, previous_policy_actions, control_frame_dt, episode_elapsed_s
            return {"policy": self.command_source.current()["pose_2d"].clone()}

    task = _PoseTask(_Pose2dChannelCommand())
    env = KineGenDirectEnv(
        _FakeDirectSession(_state([0.5, 0.5]), _post_reset([0.0, 0.0])),
        task,
        include_terminal_info=True,
    )
    obs, _rew, term, trunc, info = env.step(torch.zeros(2, 1))
    assert not bool((term | trunc).any())
    assert torch.equal(info["terminal_observation"]["policy"], torch.tensor([[2.0, 0.0, 0.0], [2.0, 0.0, 0.0]]))
    assert torch.equal(obs["policy"], torch.tensor([[1.5, 0.0, 0.0], [1.5, 0.0, 0.0]]))
    env.close()
