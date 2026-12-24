from __future__ import annotations

import math
from dataclasses import dataclass

import torch

from kinegen.application.run_config import build_run_config
from kinegen.core.config.configspec import from_mapping
from kinegen.core.config.training_spec import RslRlRunnerParametersCfg
from kinegen.tasks.locomotion import (
    SignedFeetAirTime,
    UniformVelocityCommandSource,
    quat_heading,
    tile_complete_mask,
    wrap_angle,
)
from kinegen.tasks.registry import create_default_registry
from kinegen.training.configuration import resolve_training_algorithm
from kinegen.training.rsl_rl.config import build_rsl_rl_train_config
from tests.python.builders import build_step_context


@dataclass(frozen=True, slots=True)
class _CmdCfg:
    lin_vel_x_min: float = 0.5
    lin_vel_x_max: float = 0.5
    lin_vel_y_min: float = 0.0
    lin_vel_y_max: float = 0.0
    ang_vel_z_min: float = -1.0
    ang_vel_z_max: float = 1.0
    heading_min: float = 0.0
    heading_max: float = 0.0
    heading_command: bool = True
    heading_control_stiffness: float = 0.5
    standing_probability: float = 0.0
    resampling_time_s: float = 10.0


def test_quat_heading_and_wrap_angle() -> None:
    half = math.pi / 4.0
    q = torch.tensor([[0.0, 0.0, 0.0, 1.0], [0.0, 0.0, math.sin(half), math.cos(half)]])
    torch.testing.assert_close(quat_heading(q), torch.tensor([0.0, math.pi / 2.0]), atol=1e-5, rtol=1e-5)
    wrapped = wrap_angle(torch.tensor([3.0 * math.pi / 2.0, -3.0 * math.pi / 2.0]))
    torch.testing.assert_close(wrapped, torch.tensor([-math.pi / 2.0, math.pi / 2.0]), atol=1e-5, rtol=1e-5)


def test_uniform_velocity_command_source_heading_and_resize() -> None:
    src = UniformVelocityCommandSource(config=_CmdCfg(), batch_size=2, run_seed=7)
    pose = torch.tensor([[0.0, 0.0, 0.4, 0.0, 0.0, 0.0, 1.0], [0.0, 0.0, 0.4, 0.0, 0.0, 0.70710677, 0.70710677]])
    src.reset(torch.tensor([True, True]), {"robot.body.base.body_pose": pose})
    vel = src.current()["velocity"]
    assert vel.shape == (2, 3)
    torch.testing.assert_close(vel[:, 0], torch.tensor([0.5, 0.5]))
    assert vel[0, 2].abs().item() < 1e-5
    assert vel[1, 2].item() < -0.5

    resized = src.with_batch_size(4)
    assert resized.batch_size == 4
    assert src.with_batch_size(2) is src


def test_uniform_velocity_command_source_standing() -> None:
    src = UniformVelocityCommandSource(config=_CmdCfg(standing_probability=1.0), batch_size=3, run_seed=11)
    pose = torch.tensor([[0.0, 0.0, 0.4, 0.0, 0.0, 0.0, 1.0]] * 3)
    src.reset(torch.tensor([True, True, True]), {"robot.body.base.body_pose": pose})
    torch.testing.assert_close(src.current()["velocity"], torch.zeros(3, 3))


def test_signed_feet_air_time_and_reset() -> None:
    fields = ("foot_a", "foot_b")
    term = SignedFeetAirTime(foot_contact_fields=fields, batch_size=2, default_dt=0.02)
    base_state = {
        "foot_a": torch.zeros(2, 1),
        "foot_b": torch.zeros(2, 1),
        "velocity": torch.tensor([[0.5, 0.0, 0.0], [0.0, 0.0, 0.0]]),
    }
    ctx_air = build_step_context(
        rows=2, action_dim=4, raw_state=base_state, transition_state=base_state, transition_dt=0.1
    )
    # Two airborne steps accumulate 0.2s air time.
    term.update(ctx_air, force_threshold=1.0)
    term.update(ctx_air, force_threshold=1.0)
    # Reset slot 0 -> its air time resets to 0 while slot 1 keeps 0.2s.
    term.reset(torch.tensor([True, False]))
    contact_state = {
        "foot_a": torch.tensor([[2.0], [2.0]]),
        "foot_b": torch.tensor([[0.0], [0.0]]),
        "velocity": torch.tensor([[0.5, 0.0, 0.0], [0.5, 0.0, 0.0]]),
    }
    ctx_hit = build_step_context(
        rows=2, action_dim=4, raw_state=contact_state, transition_state=contact_state, transition_dt=0.1
    )
    rew = term(ctx_hit, force_threshold=1.0, air_threshold=0.25, moving_threshold=0.1)
    # Slot 0 has air_time=0 (no first_contact); slot 1 has last_air=0.3 -> reward = +0.05.
    torch.testing.assert_close(rew, torch.tensor([0.0, 0.05]), atol=1e-6, rtol=1e-5)


def test_tile_complete_mask_radial_and_edge() -> None:
    xy = torch.tensor([[3.98, 0.0], [3.96, 0.0], [3.0, 3.0], [0.0, 0.0]])
    assert tile_complete_mask(xy, tile_size_m=8.0, edge_margin_m=0.0).tolist() == [False, False, True, False]
    assert tile_complete_mask(xy, tile_size_m=8.0, edge_margin_m=0.03).tolist() == [True, False, True, False]


def test_registry_registers_all_locomotion_tasks() -> None:
    registry = create_default_registry()
    ids = {reg.task_id for reg in registry.list()}
    assert {
        "KineGen-G1-Flat",
        "KineGen-G1-Rough",
        "KineGen-Go2-Flat",
        "KineGen-Go2-Rough",
        "KineGen-PhantomX-Walk",
        "KineGen-PhantomX-Rough",
        "KineGen-CartPole-Direct",
    }.issubset(ids)


def test_all_registered_tasks_build_valid_rsl_rl_config() -> None:
    for reg in create_default_registry().list():
        cfg = build_run_config(reg.task_id)
        from_mapping(RslRlRunnerParametersCfg, dict(cfg.runner.parameters), path="runner.parameters")
        algorithm = resolve_training_algorithm(cfg)
        train_cfg = build_rsl_rl_train_config(cfg, mode="train")
        algo_cfg = train_cfg["algorithm"]
        assert algo_cfg["class_name"] == algorithm.effective
        for key in ("value_loss_coef", "use_clipped_value_loss", "schedule", "max_grad_norm"):
            assert key in algo_cfg
        if algorithm.reference_dt_s is not None:
            assert algo_cfg["reference_dt_s"] == algorithm.reference_dt_s
