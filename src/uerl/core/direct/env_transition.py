"""Transition scoring, terminal snapshot capture, step info, and state transfer helpers."""

from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass
from typing import Any, TypeVar

import torch

from .env_helpers import clone_mapping, clone_observations, compact_context, expand_mapping
from .env_ledger import DirectEnvLedger
from .profiling import StageProfiler
from .task import DirectTask
from .types import PhysicalCommandBatch, StateBatch, StepContext, TerminationResult, TransitionState

_StateBatchT = TypeVar("_StateBatchT", bound=StateBatch)


@dataclass(frozen=True, slots=True)
class StepTransition:
    """Immutable bundle of inputs and physical outputs for one step transition."""

    step_decimation: int
    transition_dt: float
    episode_elapsed_s: torch.Tensor
    previous_state: StateBatch
    previous_task_state: StateBatch
    policy_actions: torch.Tensor
    physical_command: PhysicalCommandBatch
    command_velocity: torch.Tensor | None
    transition: TransitionState
    scored_state: StateBatch


@dataclass(frozen=True, slots=True)
class ScoredStep:
    """Typed output of scoring one physical transition against a DirectTask."""

    task_valid: torch.Tensor
    all_valid: bool
    valid_ids: torch.Tensor
    valid_terminations: TerminationResult | None
    terminated: torch.Tensor
    truncated: torch.Tensor
    rewards: torch.Tensor
    metrics: Mapping[str, torch.Tensor | float]


@dataclass(frozen=True, slots=True)
class TerminalSnapshot:
    """Pre-reset terminal raw state and observation snapshot."""

    raw_state: dict[str, torch.Tensor]
    observation: dict[str, torch.Tensor]


@dataclass(frozen=True, slots=True)
class StepResetOutcome:
    """Merged post-reset state produced at the end of one step."""

    reset_mask: torch.Tensor
    any_reset: bool
    post_reset: StateBatch | None
    next_values: dict[str, torch.Tensor]
    next_state_valid: torch.Tensor
    next_fault_code: torch.Tensor
    next_episode_index: torch.Tensor


def validate_step_actions(
    policy_actions: torch.Tensor,
    *,
    num_envs: int,
    num_actions: int,
    device: torch.device,
) -> torch.Tensor:
    """Validate raw policy actions before sampling the control window or decoding targets."""

    if policy_actions.shape != (num_envs, num_actions):
        raise ValueError(
            f"policy_actions must have shape (num_envs, num_actions) = ({num_envs}, {num_actions}), "
            f"got {tuple(policy_actions.shape)}"
        )
    if not policy_actions.is_floating_point():
        raise ValueError(f"policy_actions must have a floating-point dtype, got {policy_actions.dtype}")
    actions = policy_actions.to(device=device)
    if not bool(torch.isfinite(actions).all()):
        raise ValueError("policy_actions must contain only finite values (no NaN or Inf)")
    return actions


def score_step_transition(
    task: DirectTask,
    ledger: DirectEnvLedger,
    step: StepTransition,
) -> ScoredStep:
    """Compute terminations, rewards, and metrics while isolating faulted rows."""

    device = ledger.device
    num_envs = ledger.num_envs
    task_valid = step.transition.state_valid & step.transition.slot_fault_code.eq(0)
    all_valid = bool(task_valid.all())
    valid_terminations: TerminationResult | None = None
    metrics: Mapping[str, torch.Tensor | float] = {}

    if all_valid:
        valid_ids = ledger.all_slot_ids
        valid_context = StepContext(
            raw_state=step.previous_task_state.values,
            previous_policy_actions=ledger.previous_policy_actions,
            policy_actions=step.policy_actions,
            physical_command=step.physical_command,
            transition_state=step.scored_state.values,
            state_valid=step.scored_state.state_valid,
            slot_fault_code=step.scored_state.slot_fault_code,
            episode_steps=ledger.episode_length_buf,
            transition_dt=step.transition_dt,
            slot_ids=valid_ids,
            episode_elapsed_s=step.episode_elapsed_s,
            _all_slots_contiguous=True,
        )
        valid_terminations = task.compute_terminations(valid_context)
        terminated = valid_terminations.terminated.to(device=device, dtype=torch.bool)
        truncated = valid_terminations.truncated.to(device=device, dtype=torch.bool)
        rewards = task.compute_rewards(valid_context, valid_terminations).to(device=device, dtype=torch.float32)
        raw_metrics = task.collect_metrics(valid_context, valid_terminations)
        metrics = {
            name: value.to(device=device) if isinstance(value, torch.Tensor) else value
            for name, value in raw_metrics.items()
        }
    else:
        valid_ids = torch.nonzero(task_valid, as_tuple=False).flatten()
        terminated = torch.zeros(num_envs, dtype=torch.bool, device=device)
        truncated = torch.zeros(num_envs, dtype=torch.bool, device=device)
        terminated[~task_valid] = True
        rewards = torch.full((num_envs,), task.slot_fault_reward, dtype=torch.float32, device=device)
        if valid_ids.numel():
            valid_context = compact_context(
                step.previous_task_state,
                step.scored_state,
                step.physical_command,
                ledger.previous_policy_actions,
                step.policy_actions,
                step.transition_dt,
                ledger.episode_length_buf,
                step.episode_elapsed_s,
                valid_ids,
            )
            valid_terminations = task.compute_terminations(valid_context)
            terminated[valid_ids] = valid_terminations.terminated.to(device=device, dtype=torch.bool)
            truncated[valid_ids] = valid_terminations.truncated.to(device=device, dtype=torch.bool)
            valid_rewards = task.compute_rewards(valid_context, valid_terminations)
            rewards[valid_ids] = valid_rewards.to(device=device, dtype=torch.float32)
            metrics = expand_mapping(
                task.collect_metrics(valid_context, valid_terminations),
                valid_ids,
                num_envs,
                device,
            )

    return ScoredStep(
        task_valid=task_valid,
        all_valid=all_valid,
        valid_ids=valid_ids,
        valid_terminations=valid_terminations,
        terminated=terminated,
        truncated=truncated,
        rewards=rewards,
        metrics=metrics,
    )


def capture_terminal_snapshots(
    task: DirectTask,
    step: StepTransition,
    scored: ScoredStep,
    *,
    last_observations: Mapping[str, torch.Tensor],
    next_action_interval_dt: torch.Tensor,
) -> TerminalSnapshot:
    """Capture terminal raw state and observations with faulted-row backfill."""

    terminal_raw_state = clone_mapping(step.transition.values)
    terminal_observation = clone_observations(
        task.build_observations(
            step.scored_state.values,
            scored.task_valid,
            step.policy_actions,
            next_action_interval_dt,
            step.episode_elapsed_s,
        )
    )
    if not scored.all_valid:
        invalid = ~scored.task_valid
        for name, value in terminal_observation.items():
            value[invalid] = last_observations[name][invalid]
    return TerminalSnapshot(raw_state=terminal_raw_state, observation=terminal_observation)


def build_step_info(
    ledger: DirectEnvLedger,
    step: StepTransition,
    scored: ScoredStep,
    *,
    terminal: TerminalSnapshot,
    reset: StepResetOutcome,
    metrics: Mapping[str, torch.Tensor | float],
    terminal_episode_length: torch.Tensor,
    profiler: StageProfiler | None,
) -> tuple[Mapping[str, Any], dict[str, Any]]:
    """Assemble termination reasons and Gymnasium step ``info`` dictionary."""

    reason: Mapping[str, Any] = {}
    if scored.valid_terminations is not None:
        reason = (
            {
                name: value.to(device=ledger.device) if isinstance(value, torch.Tensor) else value
                for name, value in scored.valid_terminations.reason.items()
            }
            if scored.all_valid
            else expand_mapping(scored.valid_terminations.reason, scored.valid_ids, ledger.num_envs, ledger.device)
        )
    final_metrics: Mapping[str, torch.Tensor | float] = (
        {**metrics, **profiler.commit_step()} if profiler is not None else metrics
    )
    info: dict[str, Any] = {
        "terminal_observation": terminal.observation,
        "terminal_raw_state": terminal.raw_state,
        "terminal_observation_valid": scored.task_valid.clone(),
        "termination_reason": reason,
        "slot_fault_code": step.transition.slot_fault_code.clone(),
        "episode_index": reset.next_episode_index.clone(),
        "terminal_episode_length": terminal_episode_length,
        "episode_metrics": final_metrics,
        "transition_dt": step.transition_dt,
        "action_interval_dt": ledger.action_interval_dt.clone(),
    }
    if ledger.terrain_enabled:
        info["terrain_level"] = ledger.terrain_levels.clone()
    return reason, info


def move_state_batch(state: _StateBatchT, *, device: torch.device, clone_local: bool) -> _StateBatchT:
    """Move a typed state batch to the environment device."""

    def _move_tensor(tensor: torch.Tensor) -> torch.Tensor:
        if tensor.device != device:
            return tensor.to(device=device)
        return tensor.clone() if clone_local else tensor

    values = {name: _move_tensor(value) for name, value in state.values.items()}
    sv = state.state_valid
    if sv.device != device or sv.dtype != torch.bool:
        state_valid = sv.to(device=device, dtype=torch.bool)
    else:
        state_valid = sv.clone() if clone_local else sv
    return type(state)(
        values,
        state_valid,
        _move_tensor(state.slot_fault_code),
        _move_tensor(state.episode_index),
    )


__all__ = [
    "ScoredStep",
    "StepResetOutcome",
    "StepTransition",
    "TerminalSnapshot",
    "build_step_info",
    "capture_terminal_snapshots",
    "move_state_batch",
    "score_step_transition",
    "validate_step_actions",
]
