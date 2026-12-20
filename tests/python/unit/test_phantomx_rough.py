import torch

from kinegen.core.config.atlas import AtlasRoutes
from kinegen.core.mdp.lib.curriculum import MapTerrainLevels
from kinegen.core.mdp.managers.curriculum import CurriculumStep
from kinegen.tasks.phantomx import PHANTOMX_ROUGH_TASK_ID
from kinegen.tasks.registry import create_default_registry


def test_rough_uses_full_atlas() -> None:
    reg = create_default_registry().resolve(PHANTOMX_ROUGH_TASK_ID)
    worker = reg.worker_config_factory()
    routes = AtlasRoutes.from_worker(worker)
    assert routes and routes.rows == 10 and set(routes.columns) == set(range(20))
    assert worker.slot_count == 1024 and worker.decimation == (4, 4)
    assert reg.session_config.map_path == "/Game/Go2Rough/L_Go2Rough"


def _levels(seed: int) -> MapTerrainLevels:
    return MapTerrainLevels(
        num_envs=6,
        seed=seed,
        num_levels=10,
        terrain_size_x=8.0,
        max_episode_length_s=20.0,
        pose_field="robot.body.base_link.body_pose",
        max_init_terrain_level=5,
    )


def test_rough_progression_and_resume() -> None:
    term = _levels(42)
    state = dict(term.state_dict())
    state["levels"] = [3] * 6
    term.load_state_dict(state)
    step = CurriculumStep(
        transition_state={
            "robot.body.base_link.body_pose": torch.tensor(
                [[3.0, 3.0], [1.0, 0.0], [3.98, 0.0], [4.1, 0.0], [0.0, 0.0], [3.0, 0.0]]
            )
        },
        metrics={},
        state_valid=torch.tensor([True] * 4 + [False, True]),
        terminated=torch.tensor([False, False, False, True, True, False]),
        truncated=torch.tensor([True, True, True, False, False, True]),
        episode_lengths=torch.ones(6, dtype=torch.long),
        transition_dt=0.02,
        command_velocity=torch.tensor([[0.25, 0.0]] * 6),
    )
    term.update(step)
    assert term.levels().tolist() == [4, 2, 3, 4, 3, 3]
    resumed = _levels(7)
    resumed.load_state_dict(term.state_dict())
    assert torch.equal(resumed.levels(), term.levels())


def test_height_map_grid_order_and_units() -> None:
    from kinegen.core.inputs import HeightMap

    grid = HeightMap()
    xy = grid.offsets()
    assert len(xy) == 187
    assert xy[0] == (-0.8, -0.5) and xy[16] == (0.8, -0.5)
    assert xy[93] == (0.0, 0.0) and xy[-1] == (0.8, 0.5)
    scan = grid.resolve("scan")
    assert scan.fields[0].shape == (187,)
    assert scan.spec.parameters["alignment"] == "yaw"
    assert scan.spec.parameters["output"] == "clearance"
    assert HeightMap(size=(0.4, 0.2), resolution=0.2).resolve("small").fields[0].shape == (6,)


def test_static_height_map_matches_yaw_and_preserves_misses() -> None:
    import numpy as np

    from kinegen.core.inputs import HeightMap

    raster = np.zeros((2, 5, 5), dtype=np.float32)
    raster[1, :, 2] = np.arange(5) * 0.1
    poses = np.array(
        [[0.0, 0.0, 0.5, 0.0, 0.0, 0.70710678, 0.70710678], [0.2, 0.0, 0.5, 0.0, 0.0, 0.0, 1.0]], dtype=np.float32
    )
    grid = HeightMap(size=(0.2, 0.0))
    scan, valid = grid.sample_local(raster, np.array([1, 0], dtype=np.int64), poses, cell_size_m=0.1, offset_m=0.1)
    np.testing.assert_allclose(scan[0], [0.3, 0.2, 0.1], atol=1e-6)
    assert valid.tolist() == [[True, True, True], [True, True, False]]
    assert np.isnan(scan[1, 2])
