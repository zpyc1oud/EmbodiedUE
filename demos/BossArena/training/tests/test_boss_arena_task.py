"""Smoke checks for the external BossArena PhantomX 3.0x training package."""

from __future__ import annotations

from boss_arena_training import (
    BOSS_ASSET_PATH,
    TASK_ID,
    build_boss_direct_task_cfg,
    create_boss_runner_config,
    create_boss_task_config,
    create_boss_worker_config,
    create_registration,
)

from tests.python.unit.test_phantomx_task import _robot_spec
from uerl.core.config.configspec import from_mapping
from uerl.core.config.training_spec import RslRlRunnerParametersCfg


def test_boss_arena_registration_and_scaled_physics_contract() -> None:
    registration = create_registration()
    worker = create_boss_worker_config()
    task_cfg = create_boss_task_config()
    spec = _robot_spec()
    direct_cfg = build_boss_direct_task_cfg(task_cfg, spec, control_dt=0.035)

    assert registration.task_id == TASK_ID
    assert worker.robot_asset_path == BOSS_ASSET_PATH
    assert worker.robot_semantics is not None
    assert worker.robot_semantics.reset.distributions[0].lower_values[2] == 0.44
    assert {act.stiffness for act in worker.robot_semantics.actuators} == {720.0}
    assert {act.effort_limit for act in worker.robot_semantics.actuators} == {260.0}
    assert task_cfg.gait_frequency_hz == 1.25
    assert task_cfg.base_contact_force_threshold == 30.0
    assert "base_height_l2" in direct_cfg.rewards.terms
    assert direct_cfg.rewards.terms["gait_phase_contact"].params["contact_threshold"] == 6.0
    runner_cfg = create_boss_runner_config()
    parsed = from_mapping(RslRlRunnerParametersCfg, runner_cfg.parameters)
    assert parsed.experiment_name == "phantomx_boss"
