"""Define the framework-independent DirectTask contract for direct RL tasks."""

from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass, replace
from typing import TYPE_CHECKING, Any, cast

import torch

from uerl.core.direct.robot_observation import robot_observation_schema
from uerl.core.mdp.managers.command import (
    CommandManager,
    CommandSource,
    CurriculumBindableCommandSource,
    EmptyCommandSource,
)
from uerl.core.mdp.terms import ActionCfg, CurriculumCfg, ObservationCfg, RewardCfg, TerminationCfg
from uerl.errors import ConfigError
from uerl.policy.artifact import ControlInterface

from ..config import DirectTaskConfig
from ..config.robot import RobotSpec
from .capabilities import CapabilityStatus, TaskCapabilities, TaskCapability
from .curriculum import CurriculumManager
from .robot_action import robot_actuator_action_schema
from .robot_observation import ObservationShapeTable
from .termination import TerminationTerm, combine_termination_terms
from .types import PhysicalCommandBatch, SessionSchema, StepContext, TerminationResult

if TYPE_CHECKING:
    from uerl.core.mdp.managers.event import EventManager

    from .curriculum import CurriculumStep


@dataclass(frozen=True, slots=True)
class DirectTaskCfg:
    """Declarative managers that assemble one ManagerBasedTask implementation."""

    task: DirectTaskConfig
    actions: ActionCfg
    observations: ObservationCfg
    terminations: TerminationCfg
    rewards: RewardCfg
    curriculum: CurriculumCfg | None = None
    terrain_config_path: str | None = None
    control_interface: ControlInterface | None = None


class DirectTask:
    """Base contract for direct Python tasks without owning a Worker or Bridge connection.

    All task methods use batch-first tensors and stable Slot ordering. The Direct
    environment compacts invalid or faulted rows out of termination, reward, and
    metric mathematics, while observation building receives the full batch plus
    its validity mask. Subclasses implement ``preprocess_actions``,
    ``build_observations``, ``compute_rewards``, and ``compute_terminations``
    (or ``termination_terms``) directly; manager-driven tasks inherit from
    :class:`ManagerBasedTask`.
    """

    def __init__(
        self,
        config: DirectTaskConfig | None = None,
        robot_spec: RobotSpec | None = None,
        *,
        control_dt: float = 1.0,
        batch_size: int = 1,
        device: str | torch.device = "cpu",
        command_source: CommandSource | None = None,
        observation_shapes: ObservationShapeTable | None = None,
        extra_field_widths: Mapping[str, int] | None = None,
    ) -> None:
        if control_dt <= 0.0:
            raise ConfigError(
                f"control_dt must be positive, got {control_dt}",
                code="CONFIG_OUT_OF_RANGE",
                path="control_dt",
            )
        if batch_size <= 0:
            raise ConfigError(
                f"batch_size must be positive, got {batch_size}",
                code="CONFIG_OUT_OF_RANGE",
                path="batch_size",
            )
        self.config = DirectTaskConfig() if config is None else config
        self._curriculum_manager: CurriculumManager | None = None
        self._event_manager: EventManager | None = None
        self.robot_spec = robot_spec
        self.observation_shapes = observation_shapes
        self._extra_field_widths = dict(extra_field_widths) if extra_field_widths else None
        self.control_dt = float(control_dt)
        self._batch_size = int(batch_size)
        self._device = device
        self._commands = CommandManager(command_source)

    @property
    def state_requirements(self) -> tuple[str, ...]:
        """Return the ordered raw Worker state fields required by this Task."""

        return self.config.state_requirements

    @property
    def action_schema(self) -> tuple[str, ...]:
        """Return the ordered named physical command fields produced by this Task."""

        return self.config.action_schema

    @property
    def num_actions(self) -> int:
        """Return the default policy action width for this command schema."""

        return len(self.action_schema)

    @property
    def schema(self) -> SessionSchema:
        """Return the Task's declarative state and physical action schema."""

        if self.robot_spec is None:
            return SessionSchema((), ())
        return SessionSchema(
            robot_observation_schema(self.robot_spec, self._require_observation_shapes()),
            robot_actuator_action_schema(self.robot_spec),
        )

    def bind_robot_spec(
        self,
        robot_spec: RobotSpec,
        *,
        observation_shapes: ObservationShapeTable | None = None,
    ) -> SessionSchema:
        """Bind reflected Robot semantics before committing the Task schema."""

        self.robot_spec = robot_spec
        self.observation_shapes = observation_shapes
        self._on_robot_spec_bound(robot_spec, observation_shapes)
        return self.schema

    def _on_robot_spec_bound(
        self,
        robot_spec: RobotSpec,
        observation_shapes: ObservationShapeTable | None,
    ) -> None:
        """Hook for subclasses (e.g. ManagerBasedTask) to finish setup after binding."""

        del robot_spec, observation_shapes

    @property
    def observation_groups(self) -> Mapping[str, tuple[str, ...]]:
        """Return the named observation groups exposed to training adapters."""

        if self.robot_spec is None:
            return {"policy": ()}
        return {
            "policy": tuple(
                cast(str, item["name"])
                for item in robot_observation_schema(self.robot_spec, self._require_observation_shapes())
            )
        }

    @property
    def max_episode_steps(self) -> int:
        """Return the task timeout in Python steps, or zero when not configured."""

        return self.config.max_episode_steps

    @property
    def max_episode_duration_s(self) -> float | None:
        """Return the configured simulated-time episode horizon, if any."""

        return self.config.max_episode_duration_s

    @property
    def slot_fault_reward(self) -> float:
        """Return the fixed reward for a Worker-reported Slot fault."""

        return self.config.slot_fault_reward

    def preprocess_actions(
        self,
        policy_actions: torch.Tensor,
        raw_state: Mapping[str, torch.Tensor],
    ) -> PhysicalCommandBatch:
        """Map policy actions to named physical commands without touching UE state."""

        del policy_actions, raw_state
        raise NotImplementedError("DirectTask subclasses must implement preprocess_actions")

    def build_observations(
        self,
        raw_state: Mapping[str, torch.Tensor],
        state_valid: torch.Tensor,
        previous_policy_actions: torch.Tensor,
        control_frame_dt: torch.Tensor | None = None,
        episode_elapsed_s: torch.Tensor | None = None,
    ) -> Mapping[str, torch.Tensor]:
        """Build named observation groups from state, validity, and previous actions."""

        del raw_state, state_valid, previous_policy_actions, control_frame_dt, episode_elapsed_s
        raise NotImplementedError("DirectTask subclasses must implement build_observations")

    @property
    def termination_terms(self) -> tuple[TerminationTerm, ...]:
        """Return the named termination terms owned by this Task."""

        return ()

    def compute_terminations(self, context: StepContext) -> TerminationResult:
        """Evaluate this Task's named terms with separate timeout semantics."""

        return combine_termination_terms(self.termination_terms, context)

    def compute_rewards(
        self,
        context: StepContext,
        terminations: TerminationResult,
    ) -> torch.Tensor:
        """Compute rewards from the transition state before any reset is applied."""

        del context, terminations
        raise NotImplementedError("DirectTask subclasses must implement compute_rewards")

    def collect_metrics(
        self,
        context: StepContext,
        terminations: TerminationResult,
    ) -> Mapping[str, torch.Tensor | float]:
        """Return optional metrics without changing task control flow."""

        del context
        return {
            f"Episode_Termination/{name}": value.to(dtype=torch.float32)
            for name, value in terminations.reason.items()
            if isinstance(value, torch.Tensor) and value.shape == terminations.terminated.shape
        }

    def bind_curriculum_manager(self, manager: CurriculumManager) -> None:
        """Attach the optional curriculum manager for ``on_step`` / ``on_reset``."""

        self._curriculum_manager = manager
        self._commands.bind_curriculum_manager(manager)

    def bind_curriculum_commands(self, source: CommandSource) -> None:
        """Wire caller-supplied latch tensors into a command item that accepts them."""

        self._commands.bind_curriculum(source)

    def use_command_source(self, source: CommandSource) -> None:
        """Replace the command publisher before the observation plan is assembled."""

        self._commands = CommandManager(source)

    def align_batch(self, batch_size: int) -> None:
        """Match task-owned batch buffers to the Session Slot count before assembly."""

        if batch_size <= 0:
            raise ConfigError(
                f"batch_size must be positive, got {batch_size}",
                code="CONFIG_OUT_OF_RANGE",
                path="batch_size",
            )
        self._batch_size = int(batch_size)

    def refresh_command(
        self,
        raw_state: Mapping[str, torch.Tensor],
        *,
        dt: float | None = None,
    ) -> None:
        """Refresh the published command. ``dt`` advances a source that resamples."""

        self._commands.refresh(raw_state, dt=dt)

    def published_velocity(self) -> torch.Tensor | None:
        """Return the ``velocity`` channel when this task publishes one."""

        velocity = self._commands.current().get("velocity")
        if not isinstance(velocity, torch.Tensor):
            return None
        return velocity

    @property
    def command_source(self) -> CommandSource:
        """Return the Task's current CommandSource."""

        return self._commands.source

    def command_channels(self) -> Mapping[str, int]:
        """Return the assemble-time channel-width contract for the source."""

        return dict(self._commands.channels())

    def command_planar_speed(self) -> torch.Tensor | None:
        """Planar speed of the command that scored the latest refresh."""

        velocity = self.published_velocity()
        if velocity is None:
            return None
        return cast(torch.Tensor, torch.linalg.vector_norm(velocity[:, :2], dim=1))

    @property
    def capabilities(self) -> TaskCapabilities:
        """Report train/evaluate/export support for a direct Python Task."""

        custom_action = type(self).preprocess_actions is not DirectTask.preprocess_actions
        custom_observation = type(self).build_observations is not DirectTask.build_observations
        custom_reward = type(self).compute_rewards is not DirectTask.compute_rewards
        custom_termination = (
            type(self).compute_terminations is not DirectTask.compute_terminations
            or type(self).termination_terms is not DirectTask.termination_terms
        )
        missing = []
        if not custom_action:
            missing.append("preprocess_actions")
        if not custom_observation:
            missing.append("build_observations")
        if not custom_reward:
            missing.append("compute_rewards")
        if not custom_termination:
            missing.append("compute_terminations or termination_terms")
        if missing:
            runtime_capability = TaskCapability(
                CapabilityStatus.UNSUPPORTED,
                "Task must provide " + ", ".join(missing) + " through DirectTask methods or Managers",
            )
        else:
            runtime_capability = TaskCapability(CapabilityStatus.SUPPORTED)

        custom_plan = any(
            attr in cls.__dict__ for cls in type(self).__mro__ for attr in ("observation_plan", "action_plan")
        )
        if custom_plan:
            plan_capability = TaskCapability(
                CapabilityStatus.UNKNOWN,
                "custom plan properties are present, but their execution equivalence is not established",
            )
        else:
            plan_capability = TaskCapability(
                CapabilityStatus.UNSUPPORTED,
                "Python Task action/observation methods have no Manager-generated "
                "observation_plan/action_plan; "
                "use ManagerBasedTask action and observation declarations for export",
            )
        return TaskCapabilities(
            train=runtime_capability,
            evaluate=runtime_capability,
            export=plan_capability,
        )

    def context_with_command(self, context: StepContext) -> StepContext:
        """Attach the published velocity so reward terms read one channel."""

        if "velocity" in context.transition_state:
            return context
        self.refresh_command(context.transition_state)
        velocity = self.published_velocity()
        if velocity is None:
            return context
        updated = replace(
            context,
            transition_state={**dict(context.transition_state), "velocity": velocity},
        )
        if context._cache:
            updated._cache.update(context._cache)
        return updated

    def bind_event_manager(self, manager: EventManager | None) -> None:
        """Attach the environment's EventManager (if any) for step-time hooks."""

        self._event_manager = manager

    def on_step(self, step: CurriculumStep) -> Mapping[str, torch.Tensor | float]:
        """Advance task-owned managers after one transition (curriculum, etc.)."""

        manager = self._curriculum_manager
        if manager is None:
            return {}
        return manager.update(step)

    def capture_reward_terms(self, enabled: bool) -> None:
        """Toggle per-term reward value capture for step diagnostics."""

        del enabled

    def debug_reward_terms(self) -> Mapping[str, torch.Tensor] | None:
        """Return per-term reward values captured during the last compute_rewards call."""

        return None

    def episode_reward_log(self, reset_mask: torch.Tensor) -> dict[str, float]:
        """Pop episode-summed reward metrics for rows reset in ``reset_mask``."""

        del reset_mask
        return {}

    def on_reset(
        self,
        reset_mask: torch.Tensor,
        post_reset_values: Mapping[str, torch.Tensor],
    ) -> dict[str, Any] | None:
        """Notify task-owned managers after selected Slots enter post-reset state."""

        extras: dict[str, Any] = {}
        if self._curriculum_manager is not None:
            extras.update(self._curriculum_manager.reset(reset_mask, post_reset_values))
        extras.update(self._commands.reset(reset_mask, post_reset_values))
        return extras

    def _refresh_schema_config(self) -> None:
        if self.robot_spec is None:
            return
        state_names = tuple(
            cast(str, item["name"])
            for item in robot_observation_schema(self.robot_spec, self._require_observation_shapes())
        )
        action_names = tuple(cast(str, item["name"]) for item in robot_actuator_action_schema(self.robot_spec))
        self.config = replace(
            self.config,
            state_requirements=state_names,
            action_schema=action_names,
        )

    def _require_observation_shapes(self) -> ObservationShapeTable:
        if self.observation_shapes is None:
            raise RuntimeError("DirectTask requires UE observation shapes before schema use")
        return self.observation_shapes


__all__ = [
    "CommandSource",
    "CurriculumBindableCommandSource",
    "DirectTask",
    "DirectTaskCfg",
    "EmptyCommandSource",
]
