"""Flat PhantomX walk: frozen policy vector, rewards, physical targets and runtime metrics."""

from __future__ import annotations

import json
from collections.abc import Mapping
from dataclasses import replace
from pathlib import Path
from typing import cast

import pytest
import torch

from tests.python.builders import build_phantomx_robot_spec, build_phantomx_state, build_step_context
from tests.python.unit.robot_shape_fixtures import generic_robot_observation_shapes
from uerl.core.config.robot import RobotSpec, merge_robot_spec
from uerl.core.direct.types import PhysicalCommandBatch, StepContext
from uerl.tasks.phantomx.commands import PhantomXVelocityCommandSource
from uerl.tasks.phantomx.config import (
    PHANTOMX_COMMAND_FIELDS,
    PhantomXTaskConfig,
    load_phantomx_training_config,
)
from uerl.tasks.phantomx.mdp_terms import PHANTOMX_METRIC_OWNERSHIP, collect_phantomx_metrics
from uerl.tasks.phantomx.registration import create_phantomx_task
from uerl.tasks.phantomx.task import PhantomXTask

ROOT = Path(__file__).resolve().parents[3]
TRAINING_PATH = ROOT / "src" / "uerl" / "configs" / "phantomx" / "flat.yaml"
PARITY_DIR = ROOT / "tests" / "parity" / "cases" / "phantomx_variants"
CONTROL_DT = 0.005 * 4
SHAPES = generic_robot_observation_shapes()


def _robot_spec() -> RobotSpec:
    return build_phantomx_robot_spec(TRAINING_PATH)


class _LatchSource:
    def __init__(self, values: Mapping[str, torch.Tensor]) -> None:
        self._values = values

    def current(self) -> Mapping[str, torch.Tensor]:
        return {name: self._values[name] for name in PHANTOMX_COMMAND_FIELDS}

    def channels(self) -> Mapping[str, int]:
        return {
            PHANTOMX_COMMAND_FIELDS[0]: 2,
            PHANTOMX_COMMAND_FIELDS[1]: 1,
            PHANTOMX_COMMAND_FIELDS[2]: 2,
        }


def _state(spec: RobotSpec, *, num_envs: int = 1) -> dict[str, torch.Tensor]:
    return build_phantomx_state(
        spec,
        SHAPES,
        num_envs=num_envs,
        pose=torch.tensor([[0.4, 0.0, 0.18, 0.0, 0.0, 0.0, 1.0]]).repeat(num_envs, 1),
        linear_velocity=torch.tensor([[0.35, 0.0, 0.0]]).repeat(num_envs, 1),
        initial_command=torch.tensor([[0.4, 0.0]]).repeat(num_envs, 1),
        post_turn_command=torch.tensor([[0.5, 0.0]]).repeat(num_envs, 1),
        keep_scalar_dims=True,
    )


def _context(task: PhantomXTask, state: dict[str, torch.Tensor]) -> StepContext:
    actions = torch.zeros(1, 18)
    return build_step_context(
        rows=1,
        action_dim=18,
        raw_state=state,
        previous_policy_actions=actions,
        policy_actions=actions,
        physical_command=task.preprocess_actions(actions, state),
        transition_state=state,
        episode_steps=torch.tensor([10]),
        episode_elapsed_s=torch.tensor([10 * CONTROL_DT]),
        transition_dt=CONTROL_DT,
    )


def _state_from_case(case: Mapping[str, object]) -> dict[str, torch.Tensor]:
    raw = cast(Mapping[str, list[float]], case["raw_state"])
    return {name: torch.tensor([values], dtype=torch.float32) for name, values in raw.items()}


def test_ac_py_unit_phantomx_001_obs_reward_termination_parity() -> None:
    """Flat walking must match the frozen corpus (tol 1e-6)."""

    from uerl.core.direct.robot_action import ROBOT_ACTUATOR_TARGET_FIELD

    case = json.loads((PARITY_DIR / "walk_flat.expected.json").read_text(encoding="utf-8"))
    tol = float(cast(float, case["tolerance"]))
    expected = cast(Mapping[str, object], case["expected"])
    params = PhantomXTaskConfig()
    spec = _robot_spec()
    composed = PhantomXTask(params, robot_spec=spec, observation_shapes=SHAPES, control_dt=CONTROL_DT)
    state = _state_from_case(case)
    composed.bind_curriculum_commands(_LatchSource(state))

    prev = torch.tensor([cast(list[float], case["previous_policy_actions"])], dtype=torch.float32)
    valid = torch.ones(1, dtype=torch.bool)
    obs_composed = composed.build_observations(state, valid, prev)
    expected_policy = torch.tensor(cast(list[float], expected["policy"]), dtype=torch.float32)
    assert torch.allclose(obs_composed["policy"].reshape(-1), expected_policy, atol=tol, rtol=0.0)

    physical = composed.preprocess_actions(prev, state)
    expected_action = torch.tensor(cast(list[float], expected["action"]), dtype=torch.float32)
    assert torch.allclose(
        physical[ROBOT_ACTUATOR_TARGET_FIELD].reshape(-1),
        expected_action,
        atol=tol,
        rtol=0.0,
    )

    ctx_composed = composed.context_with_command(_context(composed, state))
    term_composed = composed.compute_terminations(ctx_composed)
    reward_manager = composed._require_rewards()
    term_vals = reward_manager.term_step_values(ctx_composed, term_composed)
    rew_composed = composed.compute_rewards(ctx_composed, term_composed)

    assert term_composed.terminated.reshape(-1).tolist() == cast(list[float], expected["terminated"])
    assert term_composed.truncated.reshape(-1).tolist() == cast(list[float], expected["truncated"])
    expected_reward = torch.tensor(cast(list[float], expected["reward"]), dtype=torch.float32)
    assert torch.allclose(rew_composed.reshape(-1), expected_reward, atol=tol, rtol=0.0)

    expected_terms = cast(Mapping[str, list[float]], expected["reward_terms"])
    assert set(term_vals) == set(expected_terms)
    assert len(expected_terms) == 9
    for name, values in expected_terms.items():
        assert torch.allclose(
            term_vals[name].reshape(-1),
            torch.tensor(values, dtype=torch.float32),
            atol=tol,
            rtol=0.0,
        )

    assert set(cast(list[str], expected["metric_keys"])) == set(PHANTOMX_METRIC_OWNERSHIP)


def test_ac_py_unit_phantomx_003_metric_keys_match_task() -> None:
    """AC_PY_UNIT_PHANTOMX_003: phantomx/* metric key sets are identical."""

    params = PhantomXTaskConfig()
    spec = _robot_spec()
    task = PhantomXTask(params, robot_spec=spec, observation_shapes=SHAPES)
    state = _state(spec)
    ctx = task.context_with_command(_context(task, state))
    terms = task.compute_terminations(ctx)
    task_keys = {key for key in task.collect_metrics(ctx, terms) if key.startswith("phantomx/")}
    composed_keys = set(collect_phantomx_metrics(ctx, terms, config=params, robot_spec=spec))
    assert composed_keys == task_keys
    assert set(PHANTOMX_METRIC_OWNERSHIP) == composed_keys
    assert set(PHANTOMX_METRIC_OWNERSHIP.values()) <= {"lib", "reward_manager", "task"}
    # Ticket 29: Episode_Termination/* is named by DirectTask, not the env.
    assert {"Episode_Termination/base_contact", "Episode_Termination/timeout"} <= set(task.collect_metrics(ctx, terms))


@pytest.mark.parametrize("reverse_topology", [False, True])
@pytest.mark.parametrize("overload", [False, True])
def test_phantomx_effort_and_reset_metrics_use_actuator_joint_order(
    reverse_topology: bool,
    overload: bool,
) -> None:
    from uerl.core.direct.robot_action import ROBOT_ACTUATOR_TARGET_FIELD

    params = PhantomXTaskConfig()
    original = _robot_spec()
    topology = original.topology
    if reverse_topology:
        topology = replace(topology, joints=tuple(reversed(topology.joints)))
    training = load_phantomx_training_config(TRAINING_PATH)
    spec = merge_robot_spec(training.robot_config, topology)
    spec = replace(
        spec,
        actuators=tuple(
            replace(actuator, default_pos=index * 0.1, stiffness=25.0, damping=0.5, effort_limit=2.8)
            for index, actuator in enumerate(spec.actuators)
        ),
    )
    task = PhantomXTask(params, robot_spec=spec, observation_shapes=SHAPES)
    state = _state(spec)
    ctx = task.context_with_command(_context(task, state))
    targets = torch.tensor([[index * 0.1 for index in range(18)]])
    for index, actuator in enumerate(spec.actuators):
        # Different velocities expose a permutation even when positions align.
        velocity = (index + 1) * 0.2
        state[f"robot.joint.{actuator.joint}.joint_velocity"] = torch.tensor([[velocity]])
        targets[0, index] += 0.02 * velocity  # 25 * offset cancels 0.5 * velocity.
    if overload:
        targets[0, 0] += 0.2  # One joint requests 5 Nm: 2.2 Nm above its limit.
    ctx = replace(
        ctx,
        raw_state=state,
        physical_command=PhysicalCommandBatch({ROBOT_ACTUATOR_TARGET_FIELD: targets}),
        episode_steps=torch.tensor([1]),
    )
    terms = task.compute_terminations(ctx)
    metrics = collect_phantomx_metrics(ctx, terms, config=params, robot_spec=spec)

    assert float(metrics["phantomx/torque_clip_fraction"]) == pytest.approx(
        1 / 18 if overload else 0.0,
        abs=1e-6,
    )
    assert float(metrics["phantomx/torque_over_limit"]) == pytest.approx(
        2.2 / 18 if overload else 0.0,
        abs=1e-6,
    )
    assert float(metrics["phantomx/reset_joint_error_max"]) == pytest.approx(0.0, abs=1e-6)


def test_registered_walk_declares_only_the_command_curriculum() -> None:
    walk = create_phantomx_task(PhantomXTaskConfig(), robot_spec=_robot_spec(), observation_shapes=SHAPES)
    assert isinstance(walk, PhantomXTask)
    assert walk._cfg is not None and walk._cfg.terrain_config_path is None
    assert walk._cfg.curriculum is not None and set(walk._cfg.curriculum.terms) == {"command"}


def test_walk_command_source_resizes_to_the_session() -> None:
    from uerl.core.mdp.managers.command import CommandTerm

    walk = create_phantomx_task(PhantomXTaskConfig())
    assert isinstance(walk.command_source, CommandTerm)
    assert isinstance(walk.command_source, PhantomXVelocityCommandSource)
    assert walk.command_source.command.shape == (256, 3)
    walk.command_source.compute(0.02)
    walk.command_source.reset()
    walk.align_batch(4)
    assert isinstance(walk.command_source, PhantomXVelocityCommandSource)
    assert walk.command_source.command.shape == (4, 3)
