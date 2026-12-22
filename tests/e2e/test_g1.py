from pathlib import Path

import pytest
import torch

from kinegen.tasks.registry import create_default_registry
from kinegen.training import build_run_config
from kinegen.training.runner import _prepare_training_task, _run_environment
from tests.e2e.support.shared_host import map_overrides

pytestmark = pytest.mark.heavy_memory


@pytest.mark.parametrize(("task_id", "width"), [("KineGen-G1-Flat", 123), ("KineGen-G1-Rough", 310)])
def test_g1_chaos(tmp_path: Path, task_id: str, width: int) -> None:
    registry = create_default_registry()
    with map_overrides(None, registry.resolve(task_id).session_config.map_path) as launch:
        config = build_run_config(
            task_id,
            overrides={
                **launch,
                "worker.slot_count": "20",
                "logging.run_directory": str(tmp_path),
                "session.connect_timeout_s": "360",
                "session.request_timeout_s": "360",
                "task.max_episode_duration_s": "0.16",
            },
        )
        task, events = _prepare_training_task(registry, config, None)
        with _run_environment(
            config, registry, task, operation="train", terrain_level=None, event_manager_factory=events
        ) as env:
            obs, _ = env.reset()
            assert obs["policy"].shape == (20, width)
            pose = env.direct_env._current_state.values["robot.body.pelvis.body_pose"]
            torch.testing.assert_close(pose[:, 2], torch.full((20,), 0.74), atol=0.001, rtol=0.0)
            torso_force = env.direct_env._current_state.values["robot.body.torso_link.contact_force"]
            assert float(torso_force.max().item()) == 0.0
            for i in range(9):
                obs, rew, done, extra = env.step(torch.zeros(20, 37))
                assert torch.isfinite(obs["policy"]).all() and torch.isfinite(rew).all()
                assert bool(done.any()) == (i == 7)
                assert bool(extra["time_outs"].all()) == (i == 7)
