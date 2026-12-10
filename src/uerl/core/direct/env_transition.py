"""Transition scoring, terminal snapshot capture, step info, and state transfer helpers."""

from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass
from typing import Any, TypeVar

import torch

from .env_helpers import clone_mapping, clone_observations, compact_context, expand_mapping
from .profiling import StageProfiler
from .task import DirectTask
from .types import PhysicalCommandBatch, StateBatch, StepContext, TerminationResult, TransitionState

_StateBatchT = TypeVar("_StateBatchT", bound=StateBatch)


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


def validate_step_actions(
    policy_actions: torch.Tensor,
    *,
    num_envs: int,
    device: torch.device,
) -> torch.Tensor:
    """Validate action batch shape and finiteness before mutating step state."""

    actions = policy_actions.to(device=device)
    if actions.ndim < 1 or actions.shape[0] != num_envs:
        raise ValueError(
            f"policy_actions first dimension must equal num_envs ({num_envs}), got shape {tuple(actions.shape)}"
        )
    if not bool(torch.isfinite(actions).all()):
        raise ValueError("policy_actions must contain only finite values (no NaN or Inf)")
    return actions


def score_step_transition(
    *,
    task: DirectTask,
    num_envs: int,
    device: torch.device,
    all_slot_ids: torch.Tensor,
    previous_policy_actions: torch.Tensor,
    episode_length_buf: torch.Tensor,
    transition: TransitionState,
    previous_task_state: StateBatch,
    scored_state: StateBatch,
    physical_command: PhysicalCommandBatch,
    policy_actions: torch.Tensor,
    transition_dt: float,
    episode_elapsed_s: torch.Tensor,
) -> ScoredStep:
    """Compute terminations, rewards, and metrics while isolating faulted rows."""

    task_valid = transition.state_valid & transition.slot_fault_code.eq(0)
    all_valid = bool(task_valid.all())
    valid_terminations: TerminationResult | None = None
    metrics: Mapping[str, torch.Tensor | float] = {}

    if all_valid:
        valid_ids = all_slot_ids
        valid_context = StepContext(
            raw_state=previous_task_state.values,
            previous_policy_actions=previous_policy_actions,
            policy_actions=policy_actions,
            physical_command=physical_command,
            transition_state=scored_state.values,
            state_valid=scored_state.state_valid,
            slot_fault_code=scored_state.slot_fault_code,
            episode_steps=episode_length_buf,
            transition_dt=transition_dt,
            slot_ids=valid_ids,
            episode_elapsed_s=episode_elapsed_s,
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
                previous_task_state,
                scored_state,
                physical_command,
                previous_policy_actions,
                policy_actions,
                transition_dt,
                episode_length_buf,
                episode_elapsed_s,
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
    *,
    task: DirectTask,
    last_observations: Mapping[str, torch.Tensor],
    transition: TransitionState,
    scored_state: StateBatch,
    task_valid: torch.Tensor,
    all_valid: bool,
    policy_actions: torch.Tensor,
    next_action_interval_dt: torch.Tensor,
    episode_elapsed_s: torch.Tensor,
) -> tuple[dict[str, torch.Tensor], dict[str, torch.Tensor]]:
    """Capture terminal raw state and observations with faulted-row backfill."""

    terminal_raw_state = clone_mapping(transition.values)
    terminal_observation = clone_observations(
        task.build_observations(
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
            value[invalid] = last_observations[name][invalid]
    return terminal_raw_state, terminal_observation


def build_step_info(
    *,
    num_envs: int,
    device: torch.device,
    profiler: StageProfiler | None,
    terrain_enabled: bool,
    terrain_levels: torch.Tensor,
    action_interval_dt: torch.Tensor,
    scored: ScoredStep,
    metrics: Mapping[str, torch.Tensor | float],
    terminal_observation: Mapping[str, torch.Tensor],
    terminal_raw_state: Mapping[str, torch.Tensor],
    transition: TransitionState,
    next_episode_index: torch.Tensor,
    terminal_episode_length: torch.Tensor,
    transition_dt: float,
) -> tuple[Mapping[str, Any], dict[str, Any]]:
    """Assemble termination reasons and Gymnasium step ``info`` dictionary."""

    reason: Mapping[str, Any] = {}
    if scored.valid_terminations is not None:
        reason = (
            {
                name: value.to(device=device) if isinstance(value, torch.Tensor) else value
                for name, value in scored.valid_terminations.reason.items()
            }
            if scored.all_valid
            else expand_mapping(scored.valid_terminations.reason, scored.valid_ids, num_envs, device)
        )
    final_metrics: Mapping[str, torch.Tensor | float] = (
        {**metrics, **profiler.commit_step()} if profiler is not None else metrics
    )
    info: dict[str, Any] = {
        "terminal_observation": terminal_observation,
        "terminal_raw_state": terminal_raw_state,
        "terminal_observation_valid": scored.task_valid.clone(),
        "termination_reason": reason,
        "slot_fault_code": transition.slot_fault_code.clone(),
        "episode_index": next_episode_index.clone(),
        "terminal_episode_length": terminal_episode_length,
        "episode_metrics": final_metrics,
        "transition_dt": transition_dt,
        "action_interval_dt": action_interval_dt.clone(),
    }
    if terrain_enabled:
        info["terrain_level"] = terrain_levels.clone()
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
    "build_step_info",
    "capture_terminal_snapshots",
    "move_state_batch",
    "score_step_transition",
    "validate_step_actions",
]
