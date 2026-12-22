from pathlib import Path

import pytest
import torch

from kinegen.tasks.phantomx import PHANTOMX_ROUGH_TASK_ID
from kinegen.tasks.registry import create_default_registry
from kinegen.training import build_run_config
from kinegen.training.runner import _prepare_training_task, _run_environment
from tests.e2e.support.shared_host import map_overrides

pytestmark = pytest.mark.heavy_memory


def test_phantomx_rough_map_reset(tmp_path: Path) -> None:
    registry = create_default_registry()
    registration = registry.resolve(PHANTOMX_ROUGH_TASK_ID)
    with map_overrides(None, registration.session_config.map_path) as launch:
        config = build_run_config(
            PHANTOMX_ROUGH_TASK_ID,
            overrides={
                **launch,
                "worker.slot_count": "40",
                "task.max_episode_duration_s": "0.06",
                "logging.run_directory": str(tmp_path),
            },
        )
        task, events = _prepare_training_task(registry, config, None)
        with _run_environment(
            config, registry, task, operation="train", terrain_level=None, event_manager_factory=events
        ) as env:
            obs, info = env.reset()
            assert info["terrain_level"].long().max().item() <= 5
            pose = env.direct_env._current_state.values["robot.body.base_link.body_pose"]
            torch.testing.assert_close(pose[:, 2], torch.full((40,), 0.18), atol=0.001, rtol=0.0)
            scan = env.direct_env._current_state.values["input.height_map.clearance"]
            assert scan.shape == (40, 187)
            assert torch.isfinite(scan).all()
            assert torch.allclose(
                scan[:, 93],
                env.direct_env._current_state.values["robot.body.base_link.ground_clearance"].flatten(),
                atol=0.01,
            )
            assert obs["policy"].shape == (40, 259)
            torch.testing.assert_close(obs["policy"], obs["critic"])
            torch.testing.assert_close(obs["policy"][:, -187:], (scan - 0.5).clamp(-1.0, 1.0))
            assert torch.isfinite(obs["policy"]).all()
            for i in range(4):
                obs, reward, done, _ = env.step(torch.zeros(40, 18))
                assert torch.isfinite(obs["policy"]).all() and torch.isfinite(reward).all()
                assert bool(done.all()) == (i == 2)
