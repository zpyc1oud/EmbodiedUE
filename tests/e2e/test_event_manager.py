"""E2E: startup EventManager term randomizes terrain levels through Session."""

from __future__ import annotations

from pathlib import Path
from typing import Any, cast
from unittest.mock import patch

import numpy as np
import pytest
import torch

from tests.e2e.support.shared_host import SharedWorkerPool, map_overrides
from tests.terrain import isolated_terrain_run
from uerl import UERLDirectEnv, UERLSession, UEWorkerSession
from uerl.core.codec import Layout
from uerl.core.config.robot import RobotSpec, RobotTopology
from uerl.core.mdp.lib.events import randomize_initial_terrain_levels
from uerl.core.mdp.managers.event import EventManager
from uerl.core.mdp.terms import EventCfg, EventTermCfg
from uerl.runtime.session import WorkerProcessController
from uerl.tasks.registry import create_default_registry
from uerl.training.configuration import ENVIRONMENT_DEVICE

pytestmark = pytest.mark.heavy_memory

SLOT_COUNT = 64


def _stub_robot_spec() -> RobotSpec:
    topology = RobotTopology(
        body_names=("base",),
        body_motion_types=("kinematic",),
        root_body_index=0,
        fixed_base=True,
        joints=(),
    )
    return RobotSpec(
        actuators=(),
        observations=(),
        reset=(),
        body_names=topology.body_names,
        topology=topology,
    )


def test_startup_terrain_level_event_reaches_session(
    tmp_path: Path,
    shared_ue_host: SharedWorkerPool | None,
) -> None:
    """AC: at least one protocol-backed startup event runs end-to-end."""

    run_directory = tmp_path / "event-startup-terrain"
    with map_overrides(shared_ue_host, "/Engine/Maps/Entry") as session_overrides:
        config = isolated_terrain_run(
            {
                **session_overrides,
                "worker.slot_count": str(SLOT_COUNT),
                "worker.run_seed": "7",
                "task.max_episode_steps": "2",
                "logging.run_directory": str(run_directory),
            },
        )
        registry = create_default_registry()
        task = registry.create_task(config.task_id, config.task)
        curriculum_manager = registry.create_curriculum(
            config.task_id,
            config.task,
            num_envs=config.worker.slot_count,
            device=ENVIRONMENT_DEVICE,
            run_seed=config.worker.run_seed,
        )
        generator = torch.Generator(device="cpu")
        generator.manual_seed(int(config.worker.run_seed))
        num_levels = int(cast(int, config.worker.terrain_config["num_levels"]))
        events = EventManager(
            EventCfg(
                terms={
                    "startup_terrain": EventTermCfg(
                        func=randomize_initial_terrain_levels,
                        mode="startup",
                        params={"num_levels": num_levels},
                    )
                }
            ),
            _stub_robot_spec(),
            batch_size=SLOT_COUNT,
            device=ENVIRONMENT_DEVICE,
            generator=generator,
        )
        raw_session = UERLSession.open(config, process_controller=WorkerProcessController())
        env: UERLDirectEnv | None = None
        try:
            adapter = UEWorkerSession(raw_session, device=ENVIRONMENT_DEVICE)
            recorded_levels: list[list[int]] = []
            original_reset = UERLSession.reset

            def record_reset(session: UERLSession, layout_id: int, payload: bytes) -> tuple[Any, bytes]:
                assert session.initialization is not None
                definition = next(
                    item
                    for item in session.initialization.bridge_result.response["layouts"]
                    if item["layout_kind"] == "reset_request"
                )
                segment = Layout.parse(definition, batch_size=SLOT_COUNT).segment("terrain_level")
                recorded_levels.append(
                    np.frombuffer(payload, dtype="<u2", count=SLOT_COUNT, offset=segment.offset).tolist()
                )
                return original_reset(session, layout_id, payload)

            with patch.object(UERLSession, "reset", record_reset):
                env = UERLDirectEnv(
                    adapter,
                    task,
                    resolved_config=config,
                    device=ENVIRONMENT_DEVICE,
                    curriculum_manager=curriculum_manager,
                    event_manager=events,
                )
            levels = env._terrain_levels.detach().cpu().to(dtype=torch.int64)
            assert levels.shape == (SLOT_COUNT,)
            assert bool((levels >= 0).all() and (levels < num_levels).all())
            # Seeded startup must not leave every Slot on level 0 for this range.
            unique_count = int(torch.unique(levels).numel())
            assert unique_count >= 2
            assert recorded_levels, "startup event must reach the actual Session RESET boundary"
            assert recorded_levels[-1] == levels.tolist()
            _, _, _, _, info = env.step(torch.zeros(SLOT_COUNT, task.num_actions))
            assert "terrain_level" in info
            print(
                f"[VERIFY] EVENT-STARTUP: unique_levels={unique_count} min={int(levels.min())} max={int(levels.max())}"
            )
        finally:
            if env is not None:
                env.close("event_startup_complete")
            else:
                raw_session.close("event_startup_complete")
