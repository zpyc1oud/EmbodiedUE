from collections.abc import Mapping
from dataclasses import replace
from functools import lru_cache, partial
from typing import Any

import torch

from ...core.config import RslRlRunnerConfig, WorkerConfig
from ...core.config.models import DirectTaskConfig
from ...core.config.robot import RobotSpec
from ...core.direct.robot_observation import ObservationShapeTable
from ...core.direct.types import StepContext, TerminationResult
from ...core.inputs import HeightMap, ResolvedInput
from ...core.mdp.managers.curriculum import CurriculumManager
from ...core.mdp.managers.event import EventManager
from ...core.mdp.terms import EventCfg
from ..registry import TaskRegistration
from ..rough_atlas import (
    ATLAS_ID,
    ROUGH_ATLAS_ENV_CONFIG,
    ROUGH_ATLAS_TILE_SIZE_M,
    rough_atlas_session_config,
    rough_spawn_event,
    rough_terrain_levels,
)
from .config import (
    PHANTOMX_FEET,
    PhantomXCommandSampling,
    PhantomXTaskConfig,
    PhantomXTrainingConfig,
    load_phantomx_training_config,
)
from .task import PhantomXTask

PHANTOMX_ROUGH_TASK_ID = "KineGen-PhantomX-Rough"
_GRID = HeightMap(output="height", start_height_m=0.6, end_depth_m=1.0)
_SCAN = _GRID.resolve("height_map", backend="ray")
_BAKED_SCAN = _GRID.resolve("height_map")
_POSE = "robot.body.base_link.body_pose"


@lru_cache(maxsize=1)
def _base_phantomx_training_config() -> PhantomXTrainingConfig:
    return load_phantomx_training_config()


def _task_config() -> PhantomXTaskConfig:
    base = _base_phantomx_training_config().task
    return replace(
        base,
        slot_fault_reward=-0.5,
        track_lin_vel_xy_weight=1.5 * 0.02,
        track_ang_vel_z_weight=0.75 * 0.02,
        lin_vel_z_l2_weight=-2.0 * 0.02,
        ang_vel_xy_l2_weight=-0.05 * 0.02,
        action_rate_l2_weight=-0.01 * 0.02,
        dof_acc_l2_weight=-2.5e-7 * 0.02,
        velocity_tracking_std=0.5,
        flat_orientation_l2_weight=0.0,
        dof_vel_l2_weight=0.0,
        gait_phase_contact_weight=0.0,
        command=replace(
            base.command,
            sampling=PhantomXCommandSampling.UNIFORM_VELOCITY,
            initial_speed_min=0.25,
            initial_speed_max=0.55,
            post_turn_speed_min=0.25,
            post_turn_speed_max=0.55,
            lateral_speed_min=-0.08,
            lateral_speed_max=0.08,
            yaw_rate_min=-0.12,
            yaw_rate_max=0.12,
            heading_command=False,
            standing_probability=0.0,
            resampling_time_min_s=20.0,
            resampling_time_max_s=20.0,
        ),
    )


def _worker(scan: ResolvedInput = _SCAN) -> WorkerConfig:
    worker = _base_phantomx_training_config().worker
    robot = worker.robot_semantics
    if robot is None:
        raise ValueError("PhantomX Rough requires robot semantics")
    actuators = tuple(replace(a, action_scale=0.445) for a in robot.actuators)
    return replace(
        worker,
        robot_semantics=replace(robot, actuators=actuators),
        environment_id=ATLAS_ID,
        environment_config=dict(ROUGH_ATLAS_ENV_CONFIG),
        inputs=(scan.spec,),
        slot_count=1024,
        decimation=(4, 4),
        run_seed=114107,
    )


def _runner() -> RslRlRunnerConfig:
    base = _base_phantomx_training_config().runner
    return replace(
        base,
        rollout_length=24,
        max_iterations=1500,
        parameters={
            **base.parameters,
            "experiment_name": "phantomx_rough",
            "run_name": "phantomx_rough",
            "hidden_dims": [512, 256, 128],
            "num_mini_batches": 4,
            "num_learning_epochs": 5,
            "learning_rate": 0.001,
            "entropy_coef": 0.01,
            "gamma": 0.99,
            "lam": 0.95,
            "init_std": 0.35,
            "save_interval": 25,
            "obs_normalization": False,
        },
    )


def _tile_complete(xy: torch.Tensor) -> torch.Tensor:
    distance: torch.Tensor = torch.linalg.vector_norm(xy, dim=1)
    return (distance > ROUGH_ATLAS_TILE_SIZE_M / 2) | (xy.abs().amax(dim=1) >= ROUGH_ATLAS_TILE_SIZE_M / 2 - 0.03)


class RoughTask(PhantomXTask):
    def __init__(self, *args: Any, scan: ResolvedInput = _SCAN, **kwargs: Any) -> None:
        self.height_field = scan.fields[0]
        self._air_time: torch.Tensor | None = None
        super().__init__(*args, **kwargs)

    def on_reset(self, reset_mask: torch.Tensor, post_reset_values: Mapping[str, torch.Tensor]) -> dict[str, Any]:
        extras = super().on_reset(reset_mask, post_reset_values)
        if self._air_time is None or self._air_time.shape[0] != len(reset_mask):
            self._air_time = torch.zeros((len(reset_mask), len(PHANTOMX_FEET)), device=reset_mask.device)
        else:
            self._air_time[reset_mask] = 0.0
        return extras

    def compute_rewards(self, context: StepContext, terminations: TerminationResult) -> torch.Tensor:
        reward = super().compute_rewards(context, terminations)
        loaded = (
            torch.column_stack([context.transition_state[f"robot.body.{foot}.contact_force"] for foot in PHANTOMX_FEET])
            > 0.25
        )
        if self._air_time is None:
            self._air_time = loaded.new_zeros((self._batch_size, len(PHANTOMX_FEET)), dtype=torch.float32)
        slots = context.slot_ids if context.slot_ids is not None else slice(None)
        previous = self._air_time[slots]
        dt = context.transition_dt if context.transition_dt is not None else self.control_dt
        landing = (loaded * (previous - 0.08).clamp(0.0, 0.30)).sum(dim=1)
        self._air_time[slots] = torch.where(loaded, 0.0, previous + dt)
        return reward + 0.01 * dt * landing

    def compute_terminations(self, context: StepContext) -> TerminationResult:
        result = super().compute_terminations(context)
        pose = context.transition_state[_POSE]
        tipped = 1.0 - 2.0 * pose[:, 3:5].square().sum(dim=1) < 0.5
        low = context.transition_state["robot.body.base_link.ground_clearance"].flatten() < 0.052
        terminated = result.terminated | tipped | low
        complete = _tile_complete(pose[:, :2]) & ~terminated
        truncated = result.truncated | complete
        return TerminationResult(
            terminated,
            truncated,
            {**result.reason, "tipped": tipped, "low_clearance": low, "timeout": truncated, "tile_complete": complete},
        )


def _task(
    config: DirectTaskConfig,
    *,
    robot_spec: RobotSpec | None = None,
    observation_shapes: ObservationShapeTable | None = None,
    scan: ResolvedInput = _SCAN,
) -> RoughTask:
    worker = _worker()
    return RoughTask(
        config,
        robot_spec=robot_spec,
        observation_shapes=observation_shapes,
        scan=scan,
        control_dt=worker.physics_dt * worker.decimation[0],
        batch_size=worker.slot_count,
    )


def _levels(config: DirectTaskConfig, num_envs: int, device: str, run_seed: int) -> CurriculumManager:
    duration = PhantomXTaskConfig.from_direct(config).max_episode_duration_s
    if duration is None:
        raise ValueError("Rough terrain progression requires an episode duration")
    return rough_terrain_levels(
        num_envs=num_envs,
        device=device,
        run_seed=run_seed,
        max_episode_length_s=duration,
        pose_field=_POSE,
        completion=_tile_complete,
    )


def _events(
    config: DirectTaskConfig, spec: RobotSpec, *, batch_size: int, device: str | torch.device, run_seed: int
) -> EventManager:
    del config
    return EventManager(
        EventCfg(terms={"spawn": rough_spawn_event(spec)}),
        spec,
        batch_size=batch_size,
        device=device,
        generator=torch.Generator().manual_seed(run_seed),
    )


_baked_task = partial(_task, scan=_BAKED_SCAN)
_baked_worker = partial(_worker, scan=_BAKED_SCAN)


def rough_registration(walk: TaskRegistration, *, baked: bool = False) -> TaskRegistration:
    return replace(
        walk,
        task_id=PHANTOMX_ROUGH_TASK_ID + ("-HeightField" if baked else ""),
        environment_id=ATLAS_ID,
        task_factory=_baked_task if baked else _task,
        worker_config_factory=_baked_worker if baked else _worker,
        task_config_factory=_task_config,
        runner_config_factory=_runner,
        session_config=rough_atlas_session_config(),
        curriculum_factory=_levels,
        event_manager_factory=_events,
    )
