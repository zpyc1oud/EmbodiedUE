"""Smoke checks for the external BossArena 10x policy tasks."""

from __future__ import annotations

import pytest
from boss_arena_training import (
    create_melee_registration,
    create_pounce_registration,
    create_pursuit_registration,
)

from tests.python.unit.robot_shape_fixtures import generic_robot_observation_shapes
from tests.python.unit.test_phantomx_task import _robot_spec
from uerl.core.config.configspec import from_mapping
from uerl.core.config.robot import merge_robot_spec
from uerl.core.config.training_spec import RslRlRunnerParametersCfg


@pytest.mark.parametrize(
    ("factory", "skill"),
    [
        (create_pursuit_registration, "Pursuit"),
        (create_melee_registration, "Melee"),
        (create_pounce_registration, "Pounce"),
    ],
)
def test_boss_arena_registration_and_scaled_physics_contract(factory, skill) -> None:
    registration = factory()
    worker = registration.worker_config_factory()
    runner = from_mapping(RslRlRunnerParametersCfg, registration.runner_config_factory().parameters)

    assert registration.task_id == f"UERL-BossArena-Boss10x-{skill}-v0"
    assert registration.session_config.map_path == "/Game/BossDemo/Maps/L_BossArena"
    assert worker.robot_asset_path == "/Game/BossDemo/Robot/SK_PhantomX_Boss.SK_PhantomX_Boss"
    assert worker.robot_semantics is not None
    spec = merge_robot_spec(worker.robot_semantics, _robot_spec().topology)
    task = registration.task_factory(registration.task_config_factory())
    task.bind_robot_spec(spec, observation_shapes=generic_robot_observation_shapes())
    assert worker.robot_semantics.reset.distributions[0].lower_values[2] == 1.85
    assert len(worker.inputs[0].parameters["offsets_m"]) == 99
    assert task.num_actions == 18
    assert runner.obs_groups.actor == ("policy",)
    assert runner.obs_groups.critic == ("critic",)
