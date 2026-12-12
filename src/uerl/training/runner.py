"""Assemble and run the task-neutral RSL-RL training workflow."""

from __future__ import annotations

import re
from collections.abc import Callable, Mapping, Sequence
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Any, Protocol, cast, runtime_checkable

from ..core.config import ResolvedRunConfig
from ..core.config.options import parse_config_options as parse_config_options
from ..core.config.robot import RobotSpec
from ..core.direct.capabilities import CapabilityStatus
from ..core.direct.curriculum import CurriculumManager
from ..core.direct.env import UERLDirectEnv
from ..core.direct.manager_task import ManagerBasedTask
from ..core.direct.profiling import StageProfiler
from ..core.direct.task import DirectTask
from ..core.inputs import ResolvedInput
from ..core.mdp.lib.curriculum import TerrainLevelTerm
from ..core.mdp.managers.event import EventManager
from ..core.mdp.plan import ActionPlan, ObservationPlan
from ..runtime.session import (
    MultiWorkerDirectSession,
    UEWorkerSession,
)
from ..tasks.evaluation import EvaluationSummary, TaskEvaluator
from ..tasks.registry import TaskRegistry, create_default_registry
from .checkpoint import TrainingOptions
from .configuration import (
    DEFAULT_TRAINING_MAP as DEFAULT_TRAINING_MAP,
)
from .configuration import (
    WORKER_LOCKSTEP_PHYSICS_ARGS as WORKER_LOCKSTEP_PHYSICS_ARGS,
)
from .configuration import (
    build_launch_overrides as build_launch_overrides,
)
from .configuration import (
    build_run_config as build_run_config,
)
from .export_contract import EXPORT_CONTRACT_FILENAME, ExportContract, write_export_contract
from .rsl_rl import UERLOnPolicyRunner, UERLVecEnvWrapper
from .rsl_rl.config import apply_rsl_rl_runtime_overrides, build_rsl_rl_train_config
from .rsl_rl.time_aware_ppo import PHANTOMX_PHYSICAL_TIME_OBJECTIVE


@runtime_checkable
class _ObservationCorruptionToggleable(Protocol):
    def enable_observation_corruption(self, generator: Any) -> None: ...


@runtime_checkable
class _HasInputRequirements(Protocol):
    @property
    def input_requirements(self) -> object: ...


@runtime_checkable
class _HasShape(Protocol):
    @property
    def shape(self) -> tuple[int, ...]: ...


# Adaptive Runs register the terrain term under this name; fixed-level Runs omit it.
_TERRAIN_CURRICULUM_TERM = "terrain"
# Keep UE/Session state and Task mathematics on CPU. RSL-RL receives this
# environment device separately and moves observations/actions to its runner
# device for model inference and PPO updates.
ENVIRONMENT_DEVICE = "cpu"


def resolve_runner_device(device: str) -> str:
    """Resolve ``auto`` to ``cuda:0`` when PyTorch CUDA is available, else ``cpu``."""

    if device == "auto":
        import torch

        return "cuda:0" if torch.cuda.is_available() else "cpu"
    return device


@dataclass(frozen=True, slots=True)
class TrainingResult:
    """Record the durable outputs of one completed training Run."""

    task_id: str
    run_directory: Path
    checkpoint: Path
    metrics_directory: Path
    normalized_hash: str
    iterations: int


def _validate_resume_and_workers(
    config: ResolvedRunConfig,
    *,
    freeze_observation_normalization: bool,
    num_workers: int,
) -> tuple[Path | None, Path]:
    import torch

    resume_checkpoint = config.runner.checkpoint
    if resume_checkpoint is not None and not resume_checkpoint.is_file():
        raise FileNotFoundError(resume_checkpoint)
    if resume_checkpoint is not None and config.task.reference_dt_s is not None:
        checkpoint_info = torch.load(resume_checkpoint, map_location="cpu", weights_only=False).get("infos")
        if (
            not isinstance(checkpoint_info, Mapping)
            or checkpoint_info.get("uerl_training_objective") != PHANTOMX_PHYSICAL_TIME_OBJECTIVE
        ):
            raise ValueError(
                "PhantomX physical-time training requires a checkpoint from the same objective; "
                "start a new Run for pre-change checkpoints"
            )
    checkpoint_path = config.logging.run_directory / "model_final.pt"
    if freeze_observation_normalization and (resume_checkpoint is None or not resume_checkpoint.is_file()):
        raise FileNotFoundError(
            f"freeze_observation_normalization requires an existing checkpoint: {resume_checkpoint or checkpoint_path}"
        )
    if num_workers < 1:
        raise ValueError("num_workers must be positive")
    return resume_checkpoint, checkpoint_path


def _prepare_training_task(
    registry: TaskRegistry,
    config: ResolvedRunConfig,
    event_manager_factory: Callable[[RobotSpec], EventManager] | None,
) -> tuple[DirectTask, object, Callable[[RobotSpec], EventManager] | None]:
    import torch

    task = registry.create_task(config.task_id, config.task)
    task.capabilities.require("train", allow_unknown=True)
    enable_noise: object = None
    if isinstance(task, _ObservationCorruptionToggleable):
        enable_noise = task.enable_observation_corruption
        noise_generator = torch.Generator()
        noise_generator.manual_seed(config.worker.run_seed)
        task.enable_observation_corruption(noise_generator)
    if event_manager_factory is None:
        registered_events = registry.resolve(config.task_id).event_manager_factory
        if registered_events is not None:

            def _resolved_factory(spec: RobotSpec) -> EventManager:
                return registered_events(
                    config.task,
                    spec,
                    batch_size=config.worker.slot_count,
                    device=ENVIRONMENT_DEVICE,
                    run_seed=config.worker.run_seed,
                )

            event_manager_factory = _resolved_factory
    return task, enable_noise, event_manager_factory


def _create_debug_recorder(
    config: ResolvedRunConfig,
    train_config: Mapping[str, Any],
    *,
    debug_trace_path: Path | None,
    debug_rollouts: int,
) -> Any:
    if debug_trace_path is None:
        return None
    from ..core.config.snapshot import resolved_config_to_yaml
    from .debug_trace import TrainingDebugRecorder

    return TrainingDebugRecorder(
        debug_trace_path,
        max_steps=min(debug_rollouts, config.runner.max_iterations) * config.runner.rollout_length,
        metadata={
            "task_id": config.task_id,
            "num_slots": config.worker.slot_count,
            "resolved_config_yaml": resolved_config_to_yaml(config),
            "rsl_rl_train_config": train_config,
            "step_unit": "policy control window; no intermediate solver substeps",
        },
    )


def _record_debug_task_plans(debug_recorder: Any, runner: UERLOnPolicyRunner, task: DirectTask) -> None:
    runner.alg.configure_debug(debug_recorder)
    if isinstance(task, ManagerBasedTask):
        try:
            plans: dict[str, object] = {
                "observations": task.observation_plan.to_json(),
                "actions": task.action_plan.to_json(),
            }
        except RuntimeError:
            plans = {"observations": None, "actions": None}
    else:
        plans = {"observations": None, "actions": None}
    plans["schema"] = task.schema.as_request()
    if task.robot_spec is not None:
        plans["actuators"] = [asdict(actuator) for actuator in task.robot_spec.actuators]
        plans["topology"] = asdict(task.robot_spec.topology)
    debug_recorder.record("task_plans", 0, plans)


def _close_training_resources(
    *,
    vec_env: UERLVecEnvWrapper | None,
    direct_env: UERLDirectEnv | None,
    session: UEWorkerSession | MultiWorkerDirectSession,
    debug_recorder: Any,
    debug_complete: bool,
) -> None:
    try:
        if vec_env is not None:
            vec_env.close("training_complete")
        elif direct_env is not None:
            direct_env.close("training_setup_failed")
        else:
            session.close("training_setup_failed")
    finally:
        if debug_recorder is not None:
            debug_recorder.close(complete=debug_complete)


def run_training(
    config: ResolvedRunConfig,
    *,
    terrain_level: int | None = None,
    event_manager_factory: Callable[[RobotSpec], EventManager] | None = None,
    restore_curriculum: bool = True,
    freeze_observation_normalization: bool = False,
    debug_trace_path: Path | None = None,
    debug_rollouts: int = 2,
    num_workers: int = 1,
) -> TrainingResult:
    """Run the resolved Task and close all acquired resources on every exit path.

    Args:
        config: Resolved immutable Run configuration.
        terrain_level: Optional zero-based terrain level fixed for every Slot.
            When set, automatic terrain promotion/demotion is disabled.
        freeze_observation_normalization: Keep checkpoint-loaded actor and
            critic observation statistics fixed during continuation.
        debug_trace_path: Stream bounded all-Slot control-step evidence to this new YAML file.
        debug_rollouts: Number of initial full rollouts to capture. Training can continue after capture.
    """

    import torch

    if config.runner.max_iterations < 1:
        raise ValueError("config.runner.max_iterations must be positive")
    if debug_rollouts < 1:
        raise ValueError("debug_rollouts must be positive")
    train_config = build_rsl_rl_train_config(config)
    if debug_trace_path is not None and debug_trace_path.exists():
        raise FileExistsError(debug_trace_path)
    apply_rsl_rl_runtime_overrides(train_config, debug_enabled=debug_trace_path is not None)
    resume_checkpoint, checkpoint_path = _validate_resume_and_workers(
        config,
        freeze_observation_normalization=freeze_observation_normalization,
        num_workers=num_workers,
    )
    torch.manual_seed(config.worker.run_seed)

    registry = create_default_registry()
    task, enable_noise, event_manager_factory = _prepare_training_task(registry, config, event_manager_factory)
    curriculum_manager = registry.create_curriculum(
        config.task_id,
        config.task,
        num_envs=config.worker.slot_count,
        device=ENVIRONMENT_DEVICE,
        run_seed=config.worker.run_seed,
    )
    session: UEWorkerSession | MultiWorkerDirectSession = (
        MultiWorkerDirectSession.open(config, num_workers=num_workers, device=ENVIRONMENT_DEVICE)
        if num_workers > 1
        else UEWorkerSession.open(config, device=ENVIRONMENT_DEVICE)
    )
    metrics_directory = config.logging.run_directory / "rsl_rl"
    direct_env: UERLDirectEnv | None = None
    vec_env: UERLVecEnvWrapper | None = None
    debug_recorder: Any = None
    debug_complete = False
    try:
        debug_recorder = _create_debug_recorder(
            config, train_config, debug_trace_path=debug_trace_path, debug_rollouts=debug_rollouts
        )
        stage_profiler = StageProfiler(
            rollout_length=config.runner.rollout_length,
            jsonl_path=(config.logging.run_directory / "stage_latency.jsonl")
            if config.logging.enable_perf_log
            else None,
        )
        if terrain_level is None:
            curriculum_manager = _attach_terrain_curriculum(config, curriculum_manager)
        direct_env = UERLDirectEnv(
            session,
            task,
            resolved_config=config,
            device=ENVIRONMENT_DEVICE,
            profiler=stage_profiler,
            curriculum_manager=curriculum_manager,
            event_manager_factory=event_manager_factory,
            initial_terrain_level=terrain_level,
            training_debug=debug_recorder,
            include_terminal_info=(debug_recorder is not None),
        )
        capabilities = task.capabilities
        capabilities.require("train")
        print(f"[CAPABILITY] {capabilities.format()}")
        vec_env = UERLVecEnvWrapper(direct_env, cfg=config)
        _maybe_write_export_contract(
            registry=registry,
            config=config,
            task=task,
            enable_noise=enable_noise,
            raw_session=session,
            vec_env=vec_env,
        )
        runner_device = resolve_runner_device(config.runner.device)
        runner = UERLOnPolicyRunner(vec_env, train_config, log_dir=str(metrics_directory), device=runner_device)
        runner.resolved_config = config
        if debug_recorder is not None:
            _record_debug_task_plans(debug_recorder, runner, task)
        runner.training_options = TrainingOptions(terrain_level, freeze_observation_normalization).to_dict()
        if resume_checkpoint is not None:
            runner.load(
                str(resume_checkpoint),
                map_location=runner_device,
                restore_curriculum=restore_curriculum,
                skip_curriculum_terms=() if terrain_level is None else (_TERRAIN_CURRICULUM_TERM,),
            )
            if freeze_observation_normalization:
                runner.freeze_observation_normalization()
        runner.learn(config.runner.max_iterations, init_at_random_ep_len=True)
        checkpoint_path.parent.mkdir(parents=True, exist_ok=True)
        runner.save(str(checkpoint_path))
        debug_complete = True
    finally:
        _close_training_resources(
            vec_env=vec_env,
            direct_env=direct_env,
            session=session,
            debug_recorder=debug_recorder,
            debug_complete=debug_complete,
        )

    return TrainingResult(
        task_id=config.task_id,
        run_directory=config.logging.run_directory,
        checkpoint=checkpoint_path,
        metrics_directory=metrics_directory,
        normalized_hash=config.normalized_hash,
        iterations=config.runner.max_iterations,
    )


def _create_eval_trace_recorder(
    config: ResolvedRunConfig,
    train_config: Mapping[str, Any],
    *,
    checkpoint: Path,
    trace_path: Path | None,
    play_controller: str,
) -> Any:
    if trace_path is None:
        return None
    if config.worker.slot_count != 1:
        raise ValueError("policy step tracing currently supports exactly one Slot")
    from .policy_trace import TaskPolicyTraceRecorder

    actor_observation_groups = tuple(train_config["obs_groups"]["actor"])
    return TaskPolicyTraceRecorder(
        trace_path,
        source={
            "task_id": config.task_id,
            "robot_id": config.worker.robot_id,
            "run_directory": config.logging.run_directory,
            "checkpoint": checkpoint,
            "map_package": config.session.map_path,
            "seed": config.worker.run_seed,
            "controller": play_controller,
            "observation_normalization": bool(config.runner.parameters.get("obs_normalization", False)),
        },
        clock={
            "physics_dt_s": config.worker.physics_dt,
            "decimation_range": list(config.worker.decimation),
        },
        actor_observation_groups=actor_observation_groups,
    )


def _attach_play_controller(
    task: DirectTask,
    config: ResolvedRunConfig,
    *,
    play_controller: str,
    fixed_velocity: tuple[float, float, float] | None,
) -> Any:
    if play_controller == "task":
        return None
    from ..tasks.controllers import PlayerVelocityController, create_play_controller

    replacement = create_play_controller(
        play_controller,
        task,
        config.worker.slot_count,
        fixed_velocity=fixed_velocity,
    )
    if replacement is None:
        return None
    task.use_command_source(replacement)
    return replacement if isinstance(replacement, PlayerVelocityController) else None


def _run_evaluation_loop(
    *,
    policy: Any,
    vec_env: UERLVecEnvWrapper,
    runner_device: str,
    steps: int,
    player_controller: Any,
    evaluator: TaskEvaluator | None,
) -> tuple[int, int, float]:
    import torch

    observations = vec_env.get_observations().to(runner_device)
    completed_episodes = 0
    episode_length_sum = 0
    reward_sum = 0.0
    with torch.inference_mode():
        for _ in range(steps):
            actions = policy(observations)
            if player_controller is not None:
                actions = player_controller.gate_actions(actions)
            previous_observations = observations
            observations, rewards, dones, extras = vec_env.step(actions.to(vec_env.device))
            observations = observations.to(runner_device)
            metrics = {**extras["log"], "transition_dt_s": extras["transition_dt"]}
            if evaluator is not None:
                evaluator.observe(
                    observations=previous_observations.to(vec_env.device),
                    actions=actions.to(vec_env.device),
                    metrics=metrics,
                    rewards=rewards,
                    dones=dones,
                    terminal_episode_lengths=extras["terminal_episode_length"],
                )
            completed_episodes += int(dones.sum().item())
            reward_sum += float(rewards.mean().item())
            episode_length_sum += int(extras["terminal_episode_length"][dones].sum().item())
    return completed_episodes, episode_length_sum, reward_sum


def _close_evaluation_resources(
    *,
    vec_env: UERLVecEnvWrapper | None,
    direct_env: UERLDirectEnv | None,
    session: UEWorkerSession | None,
) -> None:
    if vec_env is not None:
        vec_env.close("evaluation_complete")
    elif direct_env is not None:
        direct_env.close("evaluation_setup_failed")
    elif session is not None:
        session.close("evaluation_setup_failed")


def run_evaluation(
    config: ResolvedRunConfig,
    *,
    checkpoint: Path,
    steps: int,
    trace_path: Path | None = None,
    terrain_level: int | None = None,
    evaluator_factory: Callable[[float], TaskEvaluator | None] | None = None,
    restore_curriculum: bool = True,
    play_controller: str = "task",
    fixed_velocity: tuple[float, float, float] | None = None,
) -> object:
    """Run a checkpoint deterministically and aggregate fixed-horizon metrics.

    ``terrain_level`` fixes the procedural terrain tier for playback; leaving
    it unset preserves the task's adaptive curriculum.
    """

    import torch

    if steps < 1:
        raise ValueError("steps must be positive")
    if fixed_velocity is not None and play_controller != "fixed":
        raise ValueError("fixed_velocity requires play_controller='fixed'")
    if not checkpoint.is_file():
        raise FileNotFoundError(checkpoint)
    torch.manual_seed(config.worker.run_seed)

    train_config = build_rsl_rl_train_config(config)
    trace_recorder = _create_eval_trace_recorder(
        config, train_config, checkpoint=checkpoint, trace_path=trace_path, play_controller=play_controller
    )

    session: UEWorkerSession | None = None
    direct_env: UERLDirectEnv | None = None
    vec_env: UERLVecEnvWrapper | None = None
    evaluation_complete = False
    try:
        registry = create_default_registry()
        task = registry.create_task(config.task_id, config.task)
        task.capabilities.require("evaluate", allow_unknown=True)
        if trace_recorder is not None:
            # Paired traces fingerprint the exported policy and its deployment plan.
            task.capabilities.require("export", allow_unknown=True)
        task.align_batch(config.worker.slot_count)
        player_controller = _attach_play_controller(
            task, config, play_controller=play_controller, fixed_velocity=fixed_velocity
        )
        curriculum_manager = registry.create_curriculum(
            config.task_id,
            config.task,
            num_envs=config.worker.slot_count,
            device=ENVIRONMENT_DEVICE,
            run_seed=config.worker.run_seed,
        )
        if terrain_level is None:
            curriculum_manager = _attach_terrain_curriculum(config, curriculum_manager)
        else:
            # A requested playback tier is fixed for this evaluation.  A training
            # checkpoint may also contain adaptive command/terrain state; restoring
            # it into the fixed-tier manager would either change the requested tier
            # or fail when the terrain term is intentionally absent.
            restore_curriculum = False
        session = UEWorkerSession.open(config, device=ENVIRONMENT_DEVICE)
        direct_env = UERLDirectEnv(
            session,
            task,
            resolved_config=config,
            device=ENVIRONMENT_DEVICE,
            curriculum_manager=curriculum_manager,
            initial_terrain_level=terrain_level,
            step_trace_callback=None if trace_recorder is None else trace_recorder.record_step,
        )
        capabilities = task.capabilities
        capabilities.require("evaluate")
        print(f"[CAPABILITY] {capabilities.format()}")
        if trace_recorder is not None and isinstance(task, ManagerBasedTask):
            trace_recorder.set_deployment_state_fields(tuple(task.observation_plan.state_requirements))
        vec_env = UERLVecEnvWrapper(direct_env, cfg=config)
        runner_device = resolve_runner_device(config.runner.device)
        runner = UERLOnPolicyRunner(vec_env, train_config, log_dir=None, device=runner_device)
        if restore_curriculum:
            runner.load(str(checkpoint), map_location=runner_device)
        else:
            runner.load(str(checkpoint), map_location=runner_device, restore_curriculum=False)
        if trace_recorder is not None and isinstance(task, ManagerBasedTask):
            trace_recorder.set_policy_fingerprint(_export_policy_onnx_sha1(task=task, runner=runner, config=config))
        policy = runner.get_inference_policy(device=runner_device)
        sample_hz = 1.0 / (config.worker.physics_dt * config.worker.decimation[1])
        evaluator = (
            evaluator_factory(sample_hz)
            if evaluator_factory is not None
            else registry.create_evaluator(config.task_id, sample_hz=sample_hz)
        )
        completed_episodes, episode_length_sum, reward_sum = _run_evaluation_loop(
            policy=policy,
            vec_env=vec_env,
            runner_device=runner_device,
            steps=steps,
            player_controller=player_controller,
            evaluator=evaluator,
        )
        evaluation_complete = True
    finally:
        try:
            _close_evaluation_resources(vec_env=vec_env, direct_env=direct_env, session=session)
        except BaseException:
            evaluation_complete = False
            raise
        finally:
            if trace_recorder is not None:
                trace_recorder.finish(complete=evaluation_complete)

    summary = EvaluationSummary(
        task_id=config.task_id,
        checkpoint=checkpoint,
        steps=steps,
        completed_episodes=completed_episodes,
        mean_episode_length=episode_length_sum / completed_episodes if completed_episodes else 0.0,
        mean_reward=reward_sum / steps,
    )
    return evaluator.finish(summary) if evaluator is not None else summary


def _maybe_write_export_contract(
    *,
    registry: TaskRegistry,
    config: ResolvedRunConfig,
    task: DirectTask,
    enable_noise: object,
    raw_session: object,
    vec_env: UERLVecEnvWrapper,
) -> Path | None:
    """Persist ``export_contract.yaml`` inside the Run when export is statically supported."""

    plan_task = task
    if task.capabilities.export.status is not CapabilityStatus.SUPPORTED:
        if not (callable(enable_noise) and isinstance(task.robot_spec, RobotSpec)):
            return None
        clean_task = registry.create_task(config.task_id, config.task)
        clean_task.bind_robot_spec(task.robot_spec, observation_shapes=task.observation_shapes)
        if clean_task.capabilities.export.status is not CapabilityStatus.SUPPORTED:
            return None
        plan_task = clean_task

    if not isinstance(plan_task, ManagerBasedTask):
        return None
    try:
        observation_plan = plan_task.observation_plan
        action_plan = plan_task.action_plan
    except RuntimeError:
        return None
    if not isinstance(observation_plan, ObservationPlan) or not isinstance(action_plan, ActionPlan):
        return None
    control_interface = plan_task.control_interface
    raw_inputs = raw_session.input_requirements if isinstance(raw_session, _HasInputRequirements) else None
    if not isinstance(raw_inputs, Sequence) or isinstance(raw_inputs, (str, bytes)):
        return None
    input_requirements = tuple(item for item in raw_inputs if isinstance(item, ResolvedInput))
    if len(input_requirements) != len(raw_inputs):
        return None

    observations = vec_env.get_observations()
    if not isinstance(observations, Mapping):
        return None
    group_widths: dict[str, int] = {}
    for name, tensor in observations.items():
        if not isinstance(name, str) or not isinstance(tensor, _HasShape):
            return None
        tensor_shape = tensor.shape
        if not isinstance(tensor_shape, tuple) or len(tensor_shape) < 2 or type(tensor_shape[-1]) is not int:
            return None
        group_widths[name] = tensor_shape[-1]
    if not group_widths:
        return None

    contract = ExportContract(
        task_id=config.task_id,
        robot_id=config.worker.robot_id,
        observation_plan=observation_plan,
        action_plan=action_plan,
        input_requirements=input_requirements,
        observation_group_widths=group_widths,
        num_actions=action_plan.policy_width,
        control_interface=control_interface,
    )
    return write_export_contract(config.logging.run_directory / EXPORT_CONTRACT_FILENAME, contract)


def _export_policy_onnx_sha1(
    *,
    task: ManagerBasedTask,
    runner: UERLOnPolicyRunner,
    config: ResolvedRunConfig,
) -> str:
    """Fingerprint the exact ONNX payload that the UE artifact must contain."""

    import hashlib
    import tempfile

    from ..core.config.manifest import capture_git_identity
    from ..policy.artifact import ArtifactMetadata, ArtifactTiming
    from .export import export_policy, robot_runtime_from_config

    with tempfile.TemporaryDirectory(prefix="uerl-trace-artifact-") as temporary_directory:
        artifact = export_policy(
            task=task,
            runner=runner,
            output=Path(temporary_directory) / "trace-policy.uerlpol",
            metadata=ArtifactMetadata(
                run_hash=config.normalized_hash,
                git_identity=dict(capture_git_identity()),
            ),
            robot_runtime=robot_runtime_from_config(config),
            timing=ArtifactTiming(
                config.worker.physics_dt,
                config.worker.decimation[0],
                config.worker.decimation[1],
            ),
            task_id=config.task_id,
            robot_id=config.worker.robot_id,
        )
    return hashlib.sha1(artifact.onnx).hexdigest()


def _task_name(task_id: str) -> str:
    """Derive a stable generic RSL-RL name from a registered Task ID."""

    return re.sub(r"[^A-Za-z0-9]+", "_", task_id).strip("_").lower()


def _attach_terrain_curriculum(
    config: ResolvedRunConfig,
    curriculum_manager: CurriculumManager | None,
) -> CurriculumManager | None:
    """Add the registered terrain term to a normal adaptive Run.

    Training and evaluation must expose the same named curriculum terms before
    a checkpoint's curriculum state is restored.  Fixed-level playback omits
    this helper so the requested terrain tier remains unchanged.
    """

    terrain_config = config.worker.terrain_config
    if not terrain_config:
        return curriculum_manager
    terrain_term = TerrainLevelTerm(
        num_levels=cast(int, terrain_config["num_levels"]),
        num_envs=config.worker.slot_count,
        terrain_size_x=float(cast(Sequence[float], terrain_config["cell_size"])[0]),
        device=ENVIRONMENT_DEVICE,
        seed=config.worker.run_seed,
    )
    if curriculum_manager is None:
        return CurriculumManager({_TERRAIN_CURRICULUM_TERM: terrain_term})
    if _TERRAIN_CURRICULUM_TERM in curriculum_manager.terms:
        raise ValueError("curriculum manager already registers a terrain term")
    return CurriculumManager({**curriculum_manager.terms, _TERRAIN_CURRICULUM_TERM: terrain_term})


__all__ = [
    "TrainingResult",
    "WORKER_LOCKSTEP_PHYSICS_ARGS",
    "build_launch_overrides",
    "build_rsl_rl_train_config",
    "build_run_config",
    "parse_config_options",
    "run_evaluation",
    "run_training",
]
