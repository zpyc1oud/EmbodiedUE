"""Isaac-Lab-style generic contract tests across all registered built-in Tasks."""

from __future__ import annotations

import pytest

from uerl.tasks.registry import create_default_registry

pytestmark = pytest.mark.l1_fast


def _registered_task_ids() -> tuple[str, ...]:
    registry = create_default_registry(external_tasks=())
    return tuple(sorted(reg.task_id for reg in registry.list()))


def test_default_registry_contains_core_builtin_tasks() -> None:
    task_ids = _registered_task_ids()
    assert "UERL-CartPole-Direct-v0" in task_ids
    assert "UERL-PhantomX-Walk-v0" in task_ids
    assert len(task_ids) >= 2


@pytest.mark.parametrize("task_id", _registered_task_ids())
def test_registered_task_contracts_and_plans_are_consistent(task_id: str) -> None:
    """Every built-in Task must expose valid configs, schemas, plans, and capabilities."""

    registry = create_default_registry(external_tasks=())
    reg = registry.resolve(task_id)
    assert reg.task_id == task_id

    task_cfg = registry.create_task_config(task_id)
    worker_cfg = registry.create_worker_config(task_id)
    runner_cfg = registry.create_runner_config(task_id)

    assert worker_cfg.slot_count >= 1
    assert worker_cfg.physics_dt > 0.0
    min_decim, max_decim = worker_cfg.decimation
    assert 1 <= min_decim <= max_decim
    assert runner_cfg.max_iterations >= 1
    assert runner_cfg.rollout_length >= 1

    task = registry.create_task(task_id, task_cfg)
    # Robot-agnostic tasks bind action width after UE topology handshake; pre-bind num_actions >= 0.
    assert task.num_actions >= 0
    assert task.capabilities is not None
    assert task.config is not None

    # Every Task declaring observation/action plans must compile clean widths.
    obs_plan = getattr(task, "observation_plan", None)
    if obs_plan is not None:
        assert obs_plan.group_widths().get("policy", 0) > 0
    action_plan = getattr(task, "action_plan", None)
    if action_plan is not None:
        assert action_plan.action_width == task.num_actions
