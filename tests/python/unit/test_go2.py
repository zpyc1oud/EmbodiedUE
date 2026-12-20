import pytest

from kinegen.tasks.go2.config import Go2TaskConfig
from kinegen.tasks.registry import create_default_registry


@pytest.mark.parametrize(
    ("task_id", "iterations", "air", "orientation", "hidden"),
    [
        ("KineGen-Go2-Flat", 300, 0.25, -2.5, [128] * 3),
        ("KineGen-Go2-Rough", 1500, 0.01, 0.0, [512, 256, 128]),
    ],
)
def test_go2_recipe(task_id: str, iterations: int, air: float, orientation: float, hidden: list[int]) -> None:
    registry = create_default_registry()
    cfg = registry.create_task_config(task_id)
    assert isinstance(cfg, Go2TaskConfig)
    worker = registry.create_worker_config(task_id)
    runner = registry.create_runner_config(task_id)
    assert worker.physics_dt == 0.005 and worker.decimation == (4, 4)
    assert worker.slot_count == 4096 and worker.run_seed == 42
    assert cfg.max_episode_duration_s == 20.0
    assert runner.max_iterations == iterations and runner.rollout_length == 24
    dims = runner.parameters["hidden_dims"]
    assert isinstance(dims, (list, tuple)) and list(dims) == hidden
    assert cfg.reward.feet_air_time == air and cfg.reward.flat_orientation_l2 == orientation
    assert cfg.reward.track_lin_vel_xy_exp == 1.5 and cfg.reward.dof_torques_l2 == -0.0002
    assert bool(worker.inputs) == cfg.rough
    assert (registry.resolve(task_id).curriculum_factory is not None) == cfg.rough
    if cfg.rough:
        offsets = worker.inputs[0].parameters["offsets_m"]
        assert isinstance(offsets, tuple) and len(offsets) == 187
