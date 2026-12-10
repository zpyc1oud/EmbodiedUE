"""Coordinate framework-independent Direct-style environment orchestration."""

from __future__ import annotations

from collections.abc import Callable, Iterator, Mapping
from contextlib import contextmanager
from time import perf_counter
from typing import Any, TypeVar, cast

import torch

from ...errors import SessionError
from ..config import ResolvedRunConfig
from ..config.robot import RobotSpec
from ..mdp.lib.events import RecordingEventBridge
from ..mdp.managers.event import EventManager
from ..mdp.managers.recorder import RecorderManager, RecorderTerm
from .curriculum import CurriculumManager, CurriculumStep
from .env_helpers import (
    clone_mapping as _clone_mapping,
)
from .env_helpers import (
    clone_observations as _clone_observations,
)
from .env_helpers import (
    compact_context as _compact_context,
)
from .env_helpers import (
    expand_mapping as _expand_mapping,
)
from .env_helpers import (
    merge_metadata_rows as _merge_metadata_rows,
)
from .env_helpers import planar_command
from .profiling import StageProfiler
from .recorders import (
    PolicyStepTraceRecorderTerm,
    StepEndRecord,
    StepPostRecord,
    StepPreRecord,
    TrainingDebugRecorderTerm,
)
from .robot_observation import (
    ObservationShapeTable,
    validate_robot_observation_groups,
    validate_robot_observation_schema,
    validate_robot_shape_agreement,
)
from .session import DirectSession
from .task import DirectTask
from .types import (
    PhysicalCommandBatch,
    SessionSchema,
    StateBatch,
    StepContext,
    TerminationResult,
    TrainingDebugSink,
    TransitionState,
)

_planar_command = planar_command

_StateBatchT = TypeVar("_StateBatchT", bound=StateBatch)
_DEFAULT_PHYSICS_DT = 1.0 / 60.0
_DECIMATION_STREAM_SALT = 0x5EEDDEC1A7E


class UERLDirectEnv:
    """Own one typed Session and expose Gymnasium-style five-tuple semantics.

    Keep Task mathematics on valid transition rows, capture terminal data before
    Reset, and merge only the selected post-reset rows into the next state.
    Initialization or Ready failure closes the Session before propagating the
    original exception.
    """

    @property
    def min_control_dt(self) -> float:
        """Shortest physical control window negotiated for this Session."""

        return self._physics_dt * self._decimation_range[0]

    @property
    def physics_dt(self) -> float:
        """Seconds per solver step; ``episode_solver_steps`` counts these."""

        return self._physics_dt

    @property
    def step_dt(self) -> float:
        """Nominal control step duration in seconds (aligned with Isaac Lab ``step_dt``)."""

        return self.min_control_dt

    @property
    def max_episode_length(self) -> int:
        """Maximum episode length in control steps (aligned with Isaac Lab ``max_episode_length``)."""

        return self.task.max_episode_steps

    @property
    def max_episode_length_s(self) -> float | None:
        """Maximum episode duration in seconds, or ``None`` when step-counted."""

        return self.task.max_episode_duration_s

    @property
    def recorder_manager(self) -> RecorderManager[StepPreRecord, StepPostRecord, StepEndRecord]:
        """Return the active ``RecorderManager`` coordinating step/reset recorders."""

        return self._recorder_manager

    def __init__(
        self,
        typed_session: DirectSession,
        task: DirectTask,
        resolved_config: ResolvedRunConfig | None = None,
        device: str | torch.device = "cpu",
        profiler: StageProfiler | None = None,
        curriculum_manager: CurriculumManager | None = None,
        event_manager: EventManager | None = None,
        event_manager_factory: Callable[[RobotSpec], EventManager] | None = None,
        initial_terrain_level: int | None = None,
        step_trace_callback: Callable[[Mapping[str, object]], None] | None = None,
        training_debug: TrainingDebugSink | None = None,
        include_terminal_info: bool = True,
        recorder_manager: RecorderManager[StepPreRecord, StepPostRecord, StepEndRecord] | None = None,
    ) -> None:
        """Create, initialize, ready, and fully reset one typed environment."""

        self.session = typed_session
        self.task = task
        self.resolved_config = resolved_config
        self.device = torch.device(device)
        task.align_batch(typed_session.num_slots)
        self._profiler = profiler
        self.num_envs = typed_session.num_slots
        if step_trace_callback is not None and self.num_envs != 1:
            raise ValueError("policy step tracing currently supports exactly one Slot")
        self._recorder_manager = self._build_recorder_manager(
            recorder_manager=recorder_manager,
            step_trace_callback=step_trace_callback,
            training_debug=training_debug,
        )
        self._include_terminal_info = (
            bool(include_terminal_info)
            or (step_trace_callback is not None)
            or (training_debug is not None)
            or self._recorder_manager.has_terms
        )
        self._owns_fresh_batches = bool(getattr(typed_session, "owns_fresh_batches", False))

        worker_config = None if resolved_config is None else resolved_config.worker
        self._physics_dt = float(_DEFAULT_PHYSICS_DT if worker_config is None else worker_config.physics_dt)
        configured_decimation = (1, 1) if worker_config is None else worker_config.decimation
        self._decimation_range = (int(configured_decimation[0]), int(configured_decimation[1]))
        stream_seed = ((0 if worker_config is None else int(worker_config.run_seed)) ^ _DECIMATION_STREAM_SALT) & (
            (1 << 63) - 1
        )
        self._decimation_generator = torch.Generator(device="cpu")
        self._decimation_generator.manual_seed(stream_seed)
        self._action_interval_dt = torch.full(
            (self.num_envs,),
            self._physics_dt * self._decimation_range[0],
            dtype=torch.float32,
            device=self.device,
        )

        terrain_config = resolved_config.worker.terrain_config if resolved_config is not None else {}
        self._terrain_enabled = bool(terrain_config)
        self.curriculum_manager = curriculum_manager
        if curriculum_manager is not None:
            task.bind_curriculum_manager(curriculum_manager)
        if event_manager is not None and event_manager_factory is not None:
            raise SessionError("pass event_manager or event_manager_factory, not both")
        self.event_manager = event_manager
        self._event_manager_factory = event_manager_factory
        self._event_bridge = RecordingEventBridge()
        if event_manager is not None:
            event_manager.bind_bridge(self._event_bridge)
            task.bind_event_manager(event_manager)

        self._terrain_levels = self._resolve_initial_terrain_levels(
            terrain_config=terrain_config,
            curriculum_manager=curriculum_manager,
            initial_terrain_level=initial_terrain_level,
        )
        self._episode_return = torch.zeros(self.num_envs, dtype=torch.float32, device=self.device)
        self.episode_length_buf = torch.zeros(self.num_envs, dtype=torch.long, device=self.device)
        self.episode_solver_steps = torch.zeros(self.num_envs, dtype=torch.int64, device=self.device)
        self._all_slot_ids = torch.arange(self.num_envs, dtype=torch.int64, device=self.device)
        self._previous_policy_actions: torch.Tensor
        self._closed = False
        self._current_state: StateBatch
        self._last_observations: dict[str, torch.Tensor]
        self._initialize_session()

    @staticmethod
    def _build_recorder_manager(
        *,
        recorder_manager: RecorderManager[StepPreRecord, StepPostRecord, StepEndRecord] | None,
        step_trace_callback: Callable[[Mapping[str, object]], None] | None,
        training_debug: TrainingDebugSink | None,
    ) -> RecorderManager[StepPreRecord, StepPostRecord, StepEndRecord]:
        terms: dict[str, RecorderTerm[StepPreRecord, StepPostRecord, StepEndRecord]] = (
            {} if recorder_manager is None else dict(recorder_manager.terms)
        )
        if step_trace_callback is not None:
            terms["policy_step_trace"] = PolicyStepTraceRecorderTerm(step_trace_callback)
        if training_debug is not None:
            terms["training_debug"] = TrainingDebugRecorderTerm(training_debug)
        if recorder_manager is not None and step_trace_callback is None and training_debug is None:
            return recorder_manager
        return RecorderManager(terms)

    def _resolve_initial_terrain_levels(
        self,
        *,
        terrain_config: Mapping[str, Any],
        curriculum_manager: CurriculumManager | None,
        initial_terrain_level: int | None,
    ) -> torch.Tensor:
        manager_levels = None if curriculum_manager is None else curriculum_manager.terrain_levels()
        if initial_terrain_level is not None:
            if not self._terrain_enabled:
                raise SessionError("initial terrain level requires a terrain configuration")
            num_levels = cast(int, terrain_config["num_levels"])
            if not 0 <= initial_terrain_level < num_levels:
                raise SessionError("initial terrain level is outside the configured range")
            initial_levels: tuple[int, ...] = (initial_terrain_level,) * self.num_envs
        elif manager_levels is not None:
            initial_levels = tuple(int(level) for level in manager_levels.tolist())
        else:
            initial_levels = (0,) * self.num_envs
        return torch.tensor(initial_levels, dtype=torch.uint16, device=self.device)

    def _initialize_session(self) -> None:
        try:
            bound_robot_spec: RobotSpec | None = None

            def bind_and_validate(
                robot_spec: RobotSpec,
                observation_shapes: ObservationShapeTable,
            ) -> SessionSchema:
                nonlocal bound_robot_spec
                bound_robot_spec = robot_spec
                validate_robot_shape_agreement(
                    robot_spec,
                    self.session.descriptor,
                    observation_shapes,
                )
                bound_schema = self.task.bind_robot_spec(
                    robot_spec,
                    observation_shapes=observation_shapes,
                )
                validate_robot_observation_schema(
                    robot_spec,
                    bound_schema.state_requirements,
                    observation_shapes,
                )
                validate_robot_observation_groups(
                    robot_spec,
                    self.task.observation_groups,
                    observation_shapes,
                )
                return bound_schema

            self.session.initialize_with_robot_spec(self.task.schema, bind_and_validate)
            self.session.acknowledge_ready()
            if self.event_manager is None and self._event_manager_factory is not None:
                if bound_robot_spec is None:
                    raise SessionError("event_manager_factory requires a bound RobotSpec")
                self.event_manager = self._event_manager_factory(bound_robot_spec)
                self.event_manager.bind_bridge(self._event_bridge)
                self.task.bind_event_manager(self.event_manager)
                self._event_manager_factory = None
            self._previous_policy_actions = torch.zeros(
                (self.num_envs, self.task.num_actions), dtype=torch.float32, device=self.device
            )
            if self.event_manager is not None:
                self.event_manager.apply("startup")
                staged_levels = self._event_bridge.terrain_levels
                if staged_levels is not None:
                    if not self._terrain_enabled:
                        raise SessionError("startup terrain events require a terrain configuration")
                    self._terrain_levels = staged_levels.to(device=self.device, dtype=torch.uint16)
                self._flush_event_effects()
            self.reset()
        except Exception:
            self._closed = True
            self.session.close("direct_env_initialize_failed")
            raise

    def reset(self, *, seed: int | None = None) -> tuple[Mapping[str, torch.Tensor], dict[str, Any]]:
        """Reset every Slot and rebuild observations."""

        self._ensure_open()
        del seed
        reset_mask = torch.ones(self.num_envs, dtype=torch.bool, device=self.device)
        if self._recorder_manager.has_terms:
            self._recorder_manager.record_pre_reset(reset_mask)
        post_reset = self._move_state(self._reset_slots(reset_mask))
        if self.event_manager is not None:
            self.event_manager.reset(reset_mask)
        self.task.on_reset(reset_mask, post_reset.values)
        self.episode_length_buf.zero_()
        self.episode_solver_steps.zero_()
        self._episode_return.zero_()
        self._previous_policy_actions.zero_()
        self._action_interval_dt.fill_(self._physics_dt * self._decimation_range[0])
        self._current_state = post_reset
        self._last_observations = _clone_observations(
            self.task.build_observations(
                self._task_values(post_reset.values),
                post_reset.state_valid,
                self._previous_policy_actions,
                self._action_interval_dt,
                self.episode_solver_steps.to(dtype=torch.float64) * self._physics_dt,
            )
        )
        if self._recorder_manager.has_terms:
            self._recorder_manager.record_post_reset(reset_mask, post_reset)
        info: dict[str, Any] = {"episode_index": post_reset.episode_index.clone()}
        if self._terrain_enabled:
            info["terrain_level"] = self._terrain_levels.clone()
        return _clone_observations(self._last_observations), info

    def get_observations(self) -> Mapping[str, torch.Tensor]:
        """Return a cloned view of the current post-reset observation groups."""

        self._ensure_open()
        return _clone_observations(self._last_observations)

    def step(
        self,
        policy_actions: torch.Tensor,
    ) -> tuple[Mapping[str, torch.Tensor], torch.Tensor, torch.Tensor, torch.Tensor, dict[str, Any]]:
        """Execute one fixed transition, Reset, and observation sequence."""

        self._ensure_open()
        policy_actions = self._validate_step_actions(policy_actions)
        step_decimation = self._sample_step_decimation()
        transition_dt = self._physics_dt * step_decimation
        previous_state = self._current_state
        previous_task_state = StateBatch(
            self._task_values(previous_state.values),
            previous_state.state_valid,
            previous_state.slot_fault_code,
            previous_state.episode_index,
        )
        with self._stage("preprocess"):
            physical_command = self.task.preprocess_actions(policy_actions, previous_task_state.values)
        published_velocity = self.task.published_velocity()
        command_velocity = None if published_velocity is None else published_velocity.clone()
        self._record_pre_step(previous_state=previous_state, policy_actions=policy_actions)
        transition = self._execute_session_step(physical_command, step_decimation)

        self.episode_length_buf += 1
        self.episode_solver_steps += step_decimation
        episode_elapsed_s = self.episode_solver_steps.to(dtype=torch.float64) * self._physics_dt
        transition_task_state = StateBatch(
            self._task_values(transition.values),
            transition.state_valid,
            transition.slot_fault_code,
            transition.episode_index,
        )
        scored_values = dict(transition_task_state.values)
        if command_velocity is not None:
            scored_values["velocity"] = command_velocity
        scored_state = StateBatch(
            scored_values,
            transition_task_state.state_valid,
            transition_task_state.slot_fault_code,
            transition_task_state.episode_index,
        )

        with self._stage("reward_term"):
            (
                task_valid,
                all_valid,
                valid_ids,
                valid_terminations,
                terminated,
                truncated,
                rewards,
                metrics,
            ) = self._score_step_transition(
                transition=transition,
                previous_task_state=previous_task_state,
                scored_state=scored_state,
                physical_command=physical_command,
                policy_actions=policy_actions,
                transition_dt=transition_dt,
                episode_elapsed_s=episode_elapsed_s,
            )

        self._episode_return += rewards
        self._record_post_step(
            step_decimation=step_decimation,
            transition_dt=transition_dt,
            valid_ids=valid_ids,
            physical_command=physical_command,
            command_velocity=command_velocity,
            previous_task_state=previous_task_state,
            scored_state=scored_state,
            transition=transition,
            rewards=rewards,
            terminated=terminated,
            truncated=truncated,
        )

        next_action_interval_dt = torch.full((self.num_envs,), transition_dt, dtype=torch.float32, device=self.device)
        terminal_raw_state, terminal_observation = self._capture_terminal_snapshots(
            transition=transition,
            scored_state=scored_state,
            task_valid=task_valid,
            all_valid=all_valid,
            policy_actions=policy_actions,
            next_action_interval_dt=next_action_interval_dt,
            episode_elapsed_s=episode_elapsed_s,
        )

        reset_mask = terminated | truncated
        any_reset = bool(reset_mask.any())
        if any_reset:
            metrics = {**metrics, **self.task.episode_reward_log(reset_mask)}
        terminal_episode_length = self.episode_length_buf.clone()
        next_policy_actions = policy_actions.clone()
        curriculum_metrics = self.task.on_step(
            CurriculumStep(
                transition_state=transition.values,
                metrics=metrics,
                state_valid=task_valid,
                terminated=terminated,
                truncated=truncated,
                episode_lengths=terminal_episode_length,
                transition_dt=transition_dt,
                command_velocity=_planar_command(command_velocity, self.num_envs, self.device),
            )
        )
        metrics = {**metrics, **curriculum_metrics}
        manager_levels = None if self.curriculum_manager is None else self.curriculum_manager.terrain_levels()
        if manager_levels is not None:
            self._terrain_levels = manager_levels.to(device=self.device, dtype=torch.uint16)

        if any_reset and self._recorder_manager.has_terms:
            self._recorder_manager.record_pre_reset(reset_mask, transition)
        post_reset, next_values, next_state_valid, next_fault_code, next_episode_index = self._apply_step_resets(
            transition=transition,
            reset_mask=reset_mask,
            any_reset=any_reset,
            transition_dt=transition_dt,
            next_policy_actions=next_policy_actions,
            next_action_interval_dt=next_action_interval_dt,
        )
        if any_reset and self._recorder_manager.has_terms:
            self._recorder_manager.record_post_reset(reset_mask, post_reset)

        self.task.refresh_command(next_values, dt=None if any_reset else transition_dt)
        if self.event_manager is not None:
            self.event_manager.apply("interval", dt=transition_dt)
            self._flush_event_effects()

        self._current_state = (
            TransitionState(next_values, next_state_valid, next_fault_code, next_episode_index)
            if any_reset
            else transition
        )
        self._action_interval_dt = next_action_interval_dt
        self._previous_policy_actions = next_policy_actions
        with self._stage("build_obs"):
            observations = dict(
                self.task.build_observations(
                    self._task_values(next_values),
                    next_state_valid,
                    self._previous_policy_actions,
                    self._action_interval_dt,
                    self.episode_solver_steps.to(dtype=torch.float64) * self._physics_dt,
                )
            )
        self._last_observations = _clone_observations(observations)
        reason, info = self._build_step_info(
            valid_terminations=valid_terminations,
            all_valid=all_valid,
            valid_ids=valid_ids,
            metrics=metrics,
            terminal_observation=terminal_observation,
            terminal_raw_state=terminal_raw_state,
            task_valid=task_valid,
            transition=transition,
            next_episode_index=next_episode_index,
            terminal_episode_length=terminal_episode_length,
            transition_dt=transition_dt,
        )
        self._record_step_end(
            step_decimation=step_decimation,
            transition_dt=transition_dt,
            episode_elapsed_s=episode_elapsed_s,
            previous_state=previous_state,
            policy_actions=policy_actions,
            physical_command=physical_command,
            transition=transition,
            terminal_observation=terminal_observation,
            rewards=rewards,
            terminated=terminated,
            truncated=truncated,
            reason=reason,
            terminal_episode_length=terminal_episode_length,
            post_reset=post_reset,
            reset_mask=reset_mask,
            next_values=next_values,
            next_state_valid=next_state_valid,
            next_fault_code=next_fault_code,
            next_episode_index=next_episode_index,
            observations=observations,
        )
        return observations, rewards, terminated, truncated, info

    def _execute_session_step(
        self,
        physical_command: PhysicalCommandBatch,
        step_decimation: int,
    ) -> TransitionState:
        with self._stage("step_roundtrip"):
            transition = self.session.step(physical_command, step_decimation=step_decimation)
            move_start = perf_counter()
            transition = self._move_state(transition)
            state_move_s = perf_counter() - move_start
            if self._profiler is not None:
                self._profiler.record_step_details(
                    {
                        **self.session.last_step_timing,
                        "client_state_move": state_move_s,
                    }
                )
            return transition

    def _build_step_info(
        self,
        *,
        valid_terminations: TerminationResult | None,
        all_valid: bool,
        valid_ids: torch.Tensor,
        metrics: Mapping[str, torch.Tensor | float],
        terminal_observation: Mapping[str, torch.Tensor],
        terminal_raw_state: Mapping[str, torch.Tensor],
        task_valid: torch.Tensor,
        transition: TransitionState,
        next_episode_index: torch.Tensor,
        terminal_episode_length: torch.Tensor,
        transition_dt: float,
    ) -> tuple[Mapping[str, Any], dict[str, Any]]:
        reason: Mapping[str, Any] = {}
        if valid_terminations is not None:
            reason = (
                {
                    name: value.to(device=self.device) if isinstance(value, torch.Tensor) else value
                    for name, value in valid_terminations.reason.items()
                }
                if all_valid
                else _expand_mapping(valid_terminations.reason, valid_ids, self.num_envs, self.device)
            )
        final_metrics: Mapping[str, torch.Tensor | float] = (
            {**metrics, **self._profiler.commit_step()} if self._profiler is not None else metrics
        )
        info: dict[str, Any] = {
            "terminal_observation": terminal_observation,
            "terminal_raw_state": terminal_raw_state,
            "terminal_observation_valid": task_valid.clone(),
            "termination_reason": reason,
            "slot_fault_code": transition.slot_fault_code.clone(),
            "episode_index": next_episode_index.clone(),
            "terminal_episode_length": terminal_episode_length,
            "episode_metrics": final_metrics,
            "transition_dt": transition_dt,
            "action_interval_dt": self._action_interval_dt.clone(),
        }
        if self._terrain_enabled:
            info["terrain_level"] = self._terrain_levels.clone()
        return reason, info

    def _record_pre_step(self, *, previous_state: StateBatch, policy_actions: torch.Tensor) -> None:
        if not self._recorder_manager.has_terms:
            return
        self._recorder_manager.record_pre_step(
            StepPreRecord(
                num_envs=self.num_envs,
                physics_dt=self._physics_dt,
                previous_state=previous_state,
                episode_length_buf=self.episode_length_buf,
                episode_solver_steps=self.episode_solver_steps,
                action_interval_dt=self._action_interval_dt,
                last_observations=self._last_observations,
                previous_policy_actions=self._previous_policy_actions,
                policy_actions=policy_actions,
                commands=self.task.command_source.current(),
                task=self.task,
            )
        )

    def _record_post_step(
        self,
        *,
        step_decimation: int,
        transition_dt: float,
        valid_ids: torch.Tensor,
        physical_command: PhysicalCommandBatch,
        command_velocity: torch.Tensor | None,
        previous_task_state: StateBatch,
        scored_state: StateBatch,
        transition: TransitionState,
        rewards: torch.Tensor,
        terminated: torch.Tensor,
        truncated: torch.Tensor,
    ) -> None:
        if not self._recorder_manager.has_terms:
            return
        self._recorder_manager.record_post_step(
            StepPostRecord(
                num_envs=self.num_envs,
                physics_dt=self._physics_dt,
                step_decimation=step_decimation,
                transition_dt=transition_dt,
                valid_slot_ids=valid_ids,
                slot_fault_reward=self.task.slot_fault_reward,
                physical_command=physical_command,
                command_velocity=command_velocity,
                previous_task_state=previous_task_state,
                scored_state=scored_state,
                transition=transition,
                episode_length_buf=self.episode_length_buf,
                episode_solver_steps=self.episode_solver_steps,
                weighted_reward_terms_compact=self.task.debug_reward_terms(),
                rewards=rewards,
                terminated=terminated,
                truncated=truncated,
            )
        )

    def _record_step_end(
        self,
        *,
        step_decimation: int,
        transition_dt: float,
        episode_elapsed_s: torch.Tensor,
        previous_state: StateBatch,
        policy_actions: torch.Tensor,
        physical_command: PhysicalCommandBatch,
        transition: TransitionState,
        terminal_observation: Mapping[str, torch.Tensor],
        rewards: torch.Tensor,
        terminated: torch.Tensor,
        truncated: torch.Tensor,
        reason: Mapping[str, Any],
        terminal_episode_length: torch.Tensor,
        post_reset: StateBatch | None,
        reset_mask: torch.Tensor,
        next_values: Mapping[str, torch.Tensor],
        next_state_valid: torch.Tensor,
        next_fault_code: torch.Tensor,
        next_episode_index: torch.Tensor,
        observations: Mapping[str, torch.Tensor],
    ) -> None:
        if not self._recorder_manager.has_terms:
            return
        self._recorder_manager.record_step_end(
            StepEndRecord(
                num_envs=self.num_envs,
                physics_dt=self._physics_dt,
                step_decimation=step_decimation,
                transition_dt=transition_dt,
                episode_elapsed_s=episode_elapsed_s,
                previous_state=previous_state,
                policy_actions=policy_actions,
                physical_command=physical_command,
                transition=transition,
                terminal_observation=terminal_observation,
                rewards=rewards,
                terminated=terminated,
                truncated=truncated,
                reason=reason,
                terminal_episode_length=terminal_episode_length,
                post_reset=post_reset,
                reset_mask=reset_mask,
                next_values=next_values,
                next_state_valid=next_state_valid,
                next_fault_code=next_fault_code,
                next_episode_index=next_episode_index,
                episode_length_buf=self.episode_length_buf,
                episode_solver_steps=self.episode_solver_steps,
                previous_policy_actions=self._previous_policy_actions,
                commands=self.task.command_source.current(),
                observations=observations,
            )
        )

    def _capture_terminal_snapshots(
        self,
        *,
        transition: TransitionState,
        scored_state: StateBatch,
        task_valid: torch.Tensor,
        all_valid: bool,
        policy_actions: torch.Tensor,
        next_action_interval_dt: torch.Tensor,
        episode_elapsed_s: torch.Tensor,
    ) -> tuple[dict[str, torch.Tensor], dict[str, torch.Tensor]]:
        """Capture terminal raw state and observations with faulted-row backfill."""

        if not self._include_terminal_info:
            return {}, {}
        with self._stage("terminal_obs"):
            terminal_raw_state = _clone_mapping(transition.values)
            terminal_observation = _clone_observations(
                self.task.build_observations(
                    scored_state.values,
                    task_valid,
                    policy_actions,
                    next_action_interval_dt,
                    episode_elapsed_s,
                )
            )
            if not all_valid:
                invalid = ~task_valid
                for name, value in terminal_observation.items():
                    value[invalid] = self._last_observations[name][invalid]
        return terminal_raw_state, terminal_observation

    def _validate_step_actions(self, policy_actions: torch.Tensor) -> torch.Tensor:
        """Validate action batch shape and finiteness before mutating step state."""

        actions = policy_actions.to(device=self.device)
        if actions.ndim < 1 or actions.shape[0] != self.num_envs:
            raise ValueError(
                f"policy_actions first dimension must equal num_envs ({self.num_envs}), "
                f"got shape {tuple(actions.shape)}"
            )
        if not bool(torch.isfinite(actions).all()):
            raise ValueError("policy_actions must contain only finite values (no NaN or Inf)")
        return actions

    def _score_step_transition(
        self,
        *,
        transition: TransitionState,
        previous_task_state: StateBatch,
        scored_state: StateBatch,
        physical_command: PhysicalCommandBatch,
        policy_actions: torch.Tensor,
        transition_dt: float,
        episode_elapsed_s: torch.Tensor,
    ) -> tuple[
        torch.Tensor,
        bool,
        torch.Tensor,
        TerminationResult | None,
        torch.Tensor,
        torch.Tensor,
        torch.Tensor,
        Mapping[str, torch.Tensor | float],
    ]:
        """Compute terminations, rewards, and metrics while isolating faulted rows."""

        task_valid = transition.state_valid & transition.slot_fault_code.eq(0)
        all_valid = bool(task_valid.all())
        valid_terminations: TerminationResult | None = None
        metrics: Mapping[str, torch.Tensor | float] = {}

        if all_valid:
            valid_ids = self._all_slot_ids
            valid_context = StepContext(
                raw_state=previous_task_state.values,
                previous_policy_actions=self._previous_policy_actions,
                policy_actions=policy_actions,
                physical_command=physical_command,
                transition_state=scored_state.values,
                state_valid=scored_state.state_valid,
                slot_fault_code=scored_state.slot_fault_code,
                episode_steps=self.episode_length_buf,
                transition_dt=transition_dt,
                slot_ids=valid_ids,
                episode_elapsed_s=episode_elapsed_s,
                _all_slots_contiguous=True,
            )
            valid_terminations = self.task.compute_terminations(valid_context)
            terminated = valid_terminations.terminated.to(device=self.device, dtype=torch.bool)
            truncated = valid_terminations.truncated.to(device=self.device, dtype=torch.bool)
            rewards = self.task.compute_rewards(valid_context, valid_terminations).to(
                device=self.device, dtype=torch.float32
            )
            raw_metrics = self.task.collect_metrics(valid_context, valid_terminations)
            metrics = {
                name: value.to(device=self.device) if isinstance(value, torch.Tensor) else value
                for name, value in raw_metrics.items()
            }
        else:
            valid_ids = torch.nonzero(task_valid, as_tuple=False).flatten()
            terminated = torch.zeros(self.num_envs, dtype=torch.bool, device=self.device)
            truncated = torch.zeros(self.num_envs, dtype=torch.bool, device=self.device)
            terminated[~task_valid] = True
            rewards = torch.full(
                (self.num_envs,),
                self.task.slot_fault_reward,
                dtype=torch.float32,
                device=self.device,
            )
            if valid_ids.numel():
                valid_context = _compact_context(
                    previous_task_state,
                    scored_state,
                    physical_command,
                    self._previous_policy_actions,
                    policy_actions,
                    transition_dt,
                    self.episode_length_buf,
                    episode_elapsed_s,
                    valid_ids,
                )
                valid_terminations = self.task.compute_terminations(valid_context)
                terminated[valid_ids] = valid_terminations.terminated.to(device=self.device, dtype=torch.bool)
                truncated[valid_ids] = valid_terminations.truncated.to(device=self.device, dtype=torch.bool)
                valid_rewards = self.task.compute_rewards(valid_context, valid_terminations)
                rewards[valid_ids] = valid_rewards.to(device=self.device, dtype=torch.float32)
                metrics = _expand_mapping(
                    self.task.collect_metrics(valid_context, valid_terminations),
                    valid_ids,
                    self.num_envs,
                    self.device,
                )
        return task_valid, all_valid, valid_ids, valid_terminations, terminated, truncated, rewards, metrics

    def _apply_step_resets(
        self,
        *,
        transition: TransitionState,
        reset_mask: torch.Tensor,
        any_reset: bool,
        transition_dt: float,
        next_policy_actions: torch.Tensor,
        next_action_interval_dt: torch.Tensor,
    ) -> tuple[
        StateBatch | None,
        dict[str, torch.Tensor],
        torch.Tensor,
        torch.Tensor,
        torch.Tensor,
    ]:
        """Merge post-reset rows strictly for masked slots without touching surviving slots."""

        if not any_reset:
            return (
                None,
                dict(transition.values),
                transition.state_valid,
                transition.slot_fault_code,
                transition.episode_index,
            )

        next_values = (
            dict(transition.values)
            if (not self._include_terminal_info and self._owns_fresh_batches)
            else _clone_mapping(transition.values)
        )
        next_state_valid = transition.state_valid.clone()
        next_fault_code = transition.slot_fault_code.clone()
        next_episode_index = transition.episode_index.clone()
        with self._stage("reset_roundtrip"):
            post_reset_state = self._move_state(self._reset_slots(reset_mask))
        if self.event_manager is not None:
            self.event_manager.reset(reset_mask)
        for name, value in next_values.items():
            value[reset_mask] = post_reset_state.values[name][reset_mask]
        next_state_valid[reset_mask] = post_reset_state.state_valid[reset_mask]
        next_fault_code = _merge_metadata_rows(next_fault_code, post_reset_state.slot_fault_code, reset_mask)
        next_episode_index = _merge_metadata_rows(next_episode_index, post_reset_state.episode_index, reset_mask)
        self.task.refresh_command(next_values, dt=transition_dt)
        self.task.on_reset(reset_mask, post_reset_state.values)
        self.episode_length_buf[reset_mask] = 0
        self.episode_solver_steps[reset_mask] = 0
        self._episode_return[reset_mask] = 0.0
        next_policy_actions[reset_mask] = 0.0
        next_action_interval_dt[reset_mask] = self._physics_dt * self._decimation_range[0]
        return post_reset_state, next_values, next_state_valid, next_fault_code, next_episode_index

    def close(self, reason: str = "direct_env_close") -> None:
        """Close the typed Session and attached recorders exactly once."""

        if self._closed:
            return
        self._closed = True
        self._recorder_manager.close()
        self.session.close(reason)

    def curriculum_state_dict(self) -> dict[str, dict[str, object]]:
        """Return checkpoint state for the optional curriculum manager."""

        if self.curriculum_manager is None:
            return {}
        return self.curriculum_manager.state_dict()

    def load_curriculum_state_dict(self, state: Mapping[str, object]) -> None:
        """Restore curriculum state and start fresh episodes at its saved stage."""

        if self.curriculum_manager is None:
            if state:
                raise ValueError("checkpoint contains curriculum state but this Task has no curriculum")
            return
        self.curriculum_manager.load_state_dict(state)
        manager_levels = self.curriculum_manager.terrain_levels()
        if manager_levels is not None:
            self._terrain_levels = manager_levels.to(device=self.device, dtype=torch.uint16)
        self.reset()

    def random_state_dict(self) -> dict[str, object]:
        """Return the dedicated per-step decimation sampler state."""

        return {"step_decimation_generator": self._decimation_generator.get_state().clone()}

    def load_random_state_dict(self, state: Mapping[str, object]) -> None:
        """Restore the dedicated per-step decimation sampler state."""

        if set(state) != {"step_decimation_generator"}:
            raise ValueError("DirectEnv random state fields are invalid")
        generator_state = state["step_decimation_generator"]
        if not isinstance(generator_state, torch.Tensor) or generator_state.dtype != torch.uint8:
            raise ValueError("DirectEnv decimation generator state must be a uint8 tensor")
        self._decimation_generator.set_state(generator_state.detach().cpu())

    def _sample_step_decimation(self) -> int:
        """Sample one inclusive decimation range value shared by all Slots."""

        minimum, maximum = self._decimation_range
        if minimum == maximum:
            return minimum
        return int(
            torch.randint(
                minimum,
                maximum + 1,
                (),
                generator=self._decimation_generator,
                device="cpu",
            ).item()
        )

    def _reset_slots(self, reset_mask: torch.Tensor) -> StateBatch:
        """Reset through the terrain-aware Session surface when configured."""

        if self.event_manager is not None:
            self.event_manager.apply("reset", mask=reset_mask)
            staged_levels = self._event_bridge.terrain_levels
            if staged_levels is not None and self._terrain_enabled:
                merged = self._terrain_levels.to(dtype=torch.int64)
                merged[reset_mask] = staged_levels.to(dtype=torch.int64)[reset_mask]
                self._terrain_levels = merged.to(dtype=torch.uint16)
                self._event_bridge.terrain_levels = None
            staged_reset_values = self._event_bridge.robot_reset_values
            self._event_bridge.robot_reset_values = None
            self._flush_event_effects()
        else:
            staged_reset_values = None
        if self._terrain_enabled:
            if staged_reset_values is None:
                return self.session.reset(reset_mask, self._terrain_levels)
            return self.session.reset(reset_mask, self._terrain_levels, reset_values=staged_reset_values)
        if staged_reset_values is None:
            return self.session.reset(reset_mask)
        return self.session.reset(reset_mask, reset_values=staged_reset_values)

    def _flush_event_effects(self) -> None:
        """Send queued EventManager effects through the typed Session seam."""

        for effect in self._event_bridge.drain_effects():
            response = self.session.apply_event(effect)
            if effect.kind == "terrain_tier_params":
                self._apply_terrain_event_levels(response)

    def _apply_terrain_event_levels(self, response: Mapping[str, Any]) -> None:
        """Merge Worker-selected pre-generated terrain tiers into local state."""

        levels = response.get("terrain_levels")
        if not isinstance(levels, list):
            return
        merged = self._terrain_levels.to(dtype=torch.int64)
        for item in levels:
            if not isinstance(item, Mapping):
                raise SessionError("terrain event response contains an invalid level row")
            slot_id = item.get("slot_id")
            level = item.get("level")
            if (
                not isinstance(slot_id, int)
                or isinstance(slot_id, bool)
                or not isinstance(level, int)
                or isinstance(level, bool)
                or not 0 <= slot_id < self.num_envs
            ):
                raise SessionError("terrain event response contains an invalid Slot level")
            merged[slot_id] = level
        self._terrain_levels = merged.to(dtype=torch.uint16)

    def _task_values(self, values: Mapping[str, torch.Tensor]) -> Mapping[str, torch.Tensor]:
        if self.curriculum_manager is None:
            return values
        return self.curriculum_manager.transform_state(values)

    def _ensure_open(self) -> None:
        if self._closed:
            raise SessionError("Direct environment is closed")

    @contextmanager
    def _stage(self, name: str) -> Iterator[None]:
        """Single disableable profiler seam for step stages (ticket 29)."""

        if self._profiler is None:
            yield
            return
        with self._profiler.stage(name):
            yield

    def _move_state(self, state: _StateBatchT) -> _StateBatchT:
        """Move a typed state batch to the environment device."""

        target_device = self.device
        clone_local = not self._owns_fresh_batches

        def _move_tensor(tensor: torch.Tensor) -> torch.Tensor:
            if tensor.device != target_device:
                return tensor.to(device=target_device)
            return tensor.clone() if clone_local else tensor

        values = {name: _move_tensor(value) for name, value in state.values.items()}
        sv = state.state_valid
        if sv.device != target_device or sv.dtype != torch.bool:
            state_valid = sv.to(device=target_device, dtype=torch.bool)
        else:
            state_valid = sv.clone() if clone_local else sv
        return type(state)(
            values,
            state_valid,
            _move_tensor(state.slot_fault_code),
            _move_tensor(state.episode_index),
        )


__all__ = ["UERLDirectEnv"]
