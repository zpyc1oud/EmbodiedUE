"""Direct-environment recorder terms for policy step traces and training debug capture."""

from __future__ import annotations

from collections.abc import Callable, Mapping
from dataclasses import dataclass
from typing import Any

import torch

from ..mdp.managers.recorder import RecorderTerm
from .env_helpers import (
    trace_row_value as _trace_row_value,
)
from .env_helpers import (
    trace_tensor_mapping as _trace_tensor_mapping,
)
from .env_helpers import (
    trace_tensor_row as _trace_tensor_row,
)
from .task import DirectTask
from .types import PhysicalCommandBatch, StateBatch, TrainingDebugSink, TransitionState


@dataclass(frozen=True, slots=True)
class StepPreRecord:
    """Snapshot passed to ``RecorderManager.record_pre_step`` before physics stepping."""

    num_envs: int
    physics_dt: float
    previous_state: StateBatch
    episode_length_buf: torch.Tensor
    episode_solver_steps: torch.Tensor
    action_interval_dt: torch.Tensor
    last_observations: Mapping[str, torch.Tensor]
    previous_policy_actions: torch.Tensor
    policy_actions: torch.Tensor
    commands: Mapping[str, torch.Tensor]
    task: DirectTask


@dataclass(frozen=True, slots=True)
class StepPostRecord:
    """Snapshot passed to ``RecorderManager.record_post_step`` after transition scoring."""

    num_envs: int
    physics_dt: float
    step_decimation: int
    transition_dt: float
    valid_slot_ids: torch.Tensor
    slot_fault_reward: float
    physical_command: PhysicalCommandBatch
    command_velocity: torch.Tensor | None
    previous_task_state: StateBatch
    scored_state: StateBatch
    transition: TransitionState
    episode_length_buf: torch.Tensor
    episode_solver_steps: torch.Tensor
    weighted_reward_terms_compact: Mapping[str, torch.Tensor] | None
    rewards: torch.Tensor
    terminated: torch.Tensor
    truncated: torch.Tensor


@dataclass(frozen=True, slots=True)
class StepEndRecord:
    """Snapshot passed to ``RecorderManager.record_step_end`` once next observations are ready."""

    num_envs: int
    physics_dt: float
    step_decimation: int
    transition_dt: float
    episode_elapsed_s: torch.Tensor
    previous_state: StateBatch
    policy_actions: torch.Tensor
    physical_command: PhysicalCommandBatch
    transition: TransitionState
    terminal_observation: Mapping[str, torch.Tensor]
    rewards: torch.Tensor
    terminated: torch.Tensor
    truncated: torch.Tensor
    reason: Mapping[str, Any]
    terminal_episode_length: torch.Tensor
    post_reset: StateBatch | None
    reset_mask: torch.Tensor
    next_values: Mapping[str, torch.Tensor]
    next_state_valid: torch.Tensor
    next_fault_code: torch.Tensor
    next_episode_index: torch.Tensor
    episode_length_buf: torch.Tensor
    episode_solver_steps: torch.Tensor
    previous_policy_actions: torch.Tensor
    commands: Mapping[str, torch.Tensor]
    observations: Mapping[str, torch.Tensor]


class PolicyStepTraceRecorderTerm(RecorderTerm[StepPreRecord, StepPostRecord, StepEndRecord]):
    """Record single-Slot deployment step traces via a callback."""

    def __init__(self, callback: Callable[[Mapping[str, object]], None]) -> None:
        self._callback = callback
        self._trace_input: dict[str, object] | None = None
        self._input_episode_step = 0
        self._input_episode_elapsed_s = 0.0
        self._input_observation_dt_s = 0.0

    def record_pre_step(self, data: StepPreRecord | None = None) -> None:
        if data is None:
            return
        self._input_episode_step = int(data.episode_length_buf[0].item())
        self._input_episode_elapsed_s = float(data.episode_solver_steps[0].item()) * data.physics_dt
        self._input_observation_dt_s = float(data.action_interval_dt[0].item())
        self._trace_input = {
            "raw_state": _trace_tensor_mapping(data.previous_state.values, 0),
            "state_valid": bool(data.previous_state.state_valid[0].item()),
            "fault_code": int(data.previous_state.slot_fault_code[0].item()),
            "observation_groups": _trace_tensor_mapping(data.last_observations, 0),
            "previous_action": _trace_tensor_row(data.previous_policy_actions, 0),
            "commands": _trace_tensor_mapping(data.commands, 0),
        }

    def record_step_end(self, data: StepEndRecord | None = None) -> None:
        if data is None or self._trace_input is None:
            return
        trace_input = self._trace_input
        self._trace_input = None
        self._callback(
            {
                "kind": "step",
                "episode_index": int(data.previous_state.episode_index[0].item()),
                "episode_step": self._input_episode_step,
                "phase": "post_reset_input" if self._input_episode_step == 0 else "post_window_input",
                "clocks": {
                    "physics_dt_s": data.physics_dt,
                    "input_observation_dt_s": self._input_observation_dt_s,
                    "step_decimation": data.step_decimation,
                    "transition_dt_s": data.transition_dt,
                    "input_episode_elapsed_s": self._input_episode_elapsed_s,
                    "transition_episode_elapsed_s": float(data.episode_elapsed_s[0].item()),
                },
                "input": trace_input,
                "action": {
                    "policy_action": _trace_tensor_row(data.policy_actions, 0),
                    "physical_commands": _trace_tensor_mapping(data.physical_command.values, 0),
                },
                "transition": {
                    "raw_state": _trace_tensor_mapping(data.transition.values, 0),
                    "state_valid": bool(data.transition.state_valid[0].item()),
                    "fault_code": int(data.transition.slot_fault_code[0].item()),
                    "episode_index": int(data.transition.episode_index[0].item()),
                    "observation_groups": _trace_tensor_mapping(data.terminal_observation, 0),
                    "reward": float(data.rewards[0].item()),
                    "terminated": bool(data.terminated[0].item()),
                    "truncated": bool(data.truncated[0].item()),
                    "termination_reason": _trace_row_value(data.reason, 0),
                    "terminal_episode_step": int(data.terminal_episode_length[0].item()),
                },
                "reset": (
                    None
                    if data.post_reset is None
                    else {
                        "raw_state": _trace_tensor_mapping(data.next_values, 0),
                        "state_valid": bool(data.next_state_valid[0].item()),
                        "fault_code": int(data.next_fault_code[0].item()),
                        "episode_index": int(data.next_episode_index[0].item()),
                        "observation_groups": _trace_tensor_mapping(data.observations, 0),
                    }
                ),
            }
        )


class TrainingDebugRecorderTerm(RecorderTerm[StepPreRecord, StepPostRecord, StepEndRecord]):
    """Record bounded all-Slot training debug windows via a :class:`TrainingDebugSink`."""

    def __init__(self, sink: TrainingDebugSink) -> None:
        self._sink = sink
        self._control_step = 0
        self._active = False

    def record_pre_step(self, data: StepPreRecord | None = None) -> None:
        if data is None:
            return
        self._active = bool(self._sink.captures(self._control_step))
        data.task.capture_reward_terms(self._active)
        if not self._active:
            return
        self._sink.record(
            "environment_input",
            self._control_step,
            {
                "slot_ids": torch.arange(data.num_envs),
                "episode_index": data.previous_state.episode_index,
                "episode_steps": data.episode_length_buf,
                "episode_solver_steps": data.episode_solver_steps,
                "observation_dt": data.action_interval_dt,
                "raw_state": data.previous_state.values,
                "state_valid": data.previous_state.state_valid,
                "fault_code": data.previous_state.slot_fault_code,
                "observation_groups": data.last_observations,
                "commands": data.commands,
                "previous_policy_actions": data.previous_policy_actions,
                "policy_actions": data.policy_actions,
            },
        )

    def record_post_step(self, data: StepPostRecord | None = None) -> None:
        if data is None or not self._active:
            return
        self._sink.record(
            "environment_transition",
            self._control_step,
            {
                "slot_ids": torch.arange(data.num_envs),
                "valid_slot_ids": data.valid_slot_ids,
                "slot_fault_reward": data.slot_fault_reward,
                "physics_dt": data.physics_dt,
                "step_decimation": data.step_decimation,
                "transition_dt": data.transition_dt,
                "physical_commands": data.physical_command.values,
                "scored_command_velocity": data.command_velocity,
                "previous_task_state": data.previous_task_state.values,
                "reward_input_state": data.scored_state.values,
                "raw_state": data.transition.values,
                "state_valid": data.transition.state_valid,
                "fault_code": data.transition.slot_fault_code,
                "episode_index": data.transition.episode_index,
                "episode_steps": data.episode_length_buf,
                "episode_solver_steps": data.episode_solver_steps,
                "weighted_reward_terms_compact": data.weighted_reward_terms_compact,
                "rewards": data.rewards,
                "terminated": data.terminated,
                "truncated": data.truncated,
            },
        )

    def record_step_end(self, data: StepEndRecord | None = None) -> None:
        if data is None:
            return
        if self._active:
            self._sink.record(
                "environment_output",
                self._control_step,
                {
                    "slot_ids": torch.arange(data.num_envs),
                    "reset_mask": data.reset_mask,
                    "raw_state": data.next_values,
                    "state_valid": data.next_state_valid,
                    "fault_code": data.next_fault_code,
                    "episode_index": data.next_episode_index,
                    "episode_steps": data.episode_length_buf,
                    "episode_solver_steps": data.episode_solver_steps,
                    "commands": data.commands,
                    "observation_groups": data.observations,
                    "previous_policy_actions": data.previous_policy_actions,
                    "terminal_observation": data.terminal_observation,
                    "termination_reason": data.reason,
                },
            )
        self._control_step += 1


__all__ = [
    "PolicyStepTraceRecorderTerm",
    "StepEndRecord",
    "StepPostRecord",
    "StepPreRecord",
    "TrainingDebugRecorderTerm",
]
