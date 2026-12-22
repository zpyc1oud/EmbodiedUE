from dataclasses import replace

import torch

from kinegen.core.mdp.managers.curriculum import CurriculumStep
from kinegen.tasks.phantomx.config import PHANTOMX_FEET
from kinegen.tasks.phantomx.env_cfg import (
    create_phantomx_rough_curriculum,
    create_phantomx_rough_task_config,
)
from kinegen.tasks.phantomx.task import PhantomXRoughTask
from tests.python.builders import build_phantomx_robot_spec, build_phantomx_state, build_step_context
from tests.python.unit.robot_shape_fixtures import generic_robot_observation_shapes


def test_edge_completion_promotes_only_upright_slots() -> None:
    spec = build_phantomx_robot_spec()
    shapes = generic_robot_observation_shapes()
    cfg = create_phantomx_rough_task_config()
    task = PhantomXRoughTask(cfg, batch_size=5, robot_spec=spec, observation_shapes=shapes)
    pose = torch.tensor([[3.97, 0.0, 0.18, 0.0, 0.0, 0.0, 1.0]] * 5)
    pose[1, 0] = 3.96
    pose[2, :2] = 3.0
    pose[3, 3:] = torch.tensor([1.0, 0.0, 0.0, 0.0])
    state = build_phantomx_state(spec, shapes, num_envs=5, pose=pose)
    state["robot.body.base_link.ground_clearance"] = torch.tensor([[0.18]] * 4 + [[0.051]])
    ctx = build_step_context(
        rows=5,
        episode_elapsed_s=torch.zeros(5),
        action_dim=18,
        raw_state=state,
        transition_state=state,
        transition_dt=0.02,
    )
    result = task.compute_terminations(ctx)
    assert result.terminated.tolist() == [False, False, False, True, True]
    assert result.truncated.tolist() == [True, False, True, False, False]
    levels = create_phantomx_rough_curriculum(cfg, 5, "cpu", 42)

    metrics = levels.update(
        CurriculumStep(
            transition_state=state,
            metrics={},
            state_valid=ctx.state_valid,
            terminated=result.terminated,
            truncated=result.truncated,
            episode_lengths=ctx.episode_steps,
            transition_dt=0.02,
            command_velocity=torch.tensor([[0.25, 0.0]] * 5),
        )
    )
    assert metrics["Curriculum/terrain/promoted"] == 2


def test_landing_bonus_paid_once_and_reset_by_slot() -> None:
    spec = build_phantomx_robot_spec()
    shapes = generic_robot_observation_shapes()
    task = PhantomXRoughTask(
        create_phantomx_rough_task_config(), batch_size=2, robot_spec=spec, observation_shapes=shapes
    )
    state = build_phantomx_state(spec, shapes, num_envs=2)
    ctx = build_step_context(
        rows=2,
        episode_elapsed_s=torch.zeros(2),
        action_dim=18,
        raw_state=state,
        transition_state=state,
        transition_dt=0.02,
    )
    terms = task.compute_terminations(ctx)
    for _ in range(10):
        task.compute_rewards(ctx, terms)
    task.on_reset(torch.tensor([True, False]), state)
    landing = dict(state)
    landing[f"robot.body.{PHANTOMX_FEET[0]}.contact_force"] = torch.ones(2, 1)
    contact = replace(ctx, transition_state=landing)
    first = task.compute_rewards(contact, terms)
    second = task.compute_rewards(contact, terms)
    torch.testing.assert_close(first - second, torch.tensor([0.0, 0.02 * 0.01 * (0.20 - 0.08)]), atol=1e-8, rtol=1e-4)
    changed = task.compute_rewards(replace(contact, policy_actions=torch.ones(2, 18)), terms)
    torch.testing.assert_close(second - changed, torch.full((2,), 18 * 0.01 * 0.02))
