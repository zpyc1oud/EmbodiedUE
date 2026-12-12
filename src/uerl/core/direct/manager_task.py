"""Define the ManagerBasedTask workflow aligned with declarative MDP managers."""

from __future__ import annotations

from collections.abc import Callable, Mapping
from typing import Any

import torch

from uerl.core.mdp.managers.action import ActionManager
from uerl.core.mdp.managers.command import CommandSource
from uerl.core.mdp.managers.observation import ObservationManager
from uerl.core.mdp.managers.reward import RewardManager
from uerl.core.mdp.managers.termination import TerminationManager
from uerl.core.mdp.plan import ActionPlan, ObservationPlan
from uerl.errors import ConfigError
from uerl.policy.artifact import ControlInterface

from ..config import DirectTaskConfig
from ..config.robot import RobotSpec
from .capabilities import CapabilityStatus, TaskCapabilities, TaskCapability
from .robot_action import ROBOT_ACTUATOR_TARGET_FIELD
from .robot_observation import ObservationShapeTable
from .task import DirectTask, DirectTaskCfg
from .types import PhysicalCommandBatch, StepContext, TerminationResult

ManagerBasedTaskCfg = DirectTaskCfg


class ManagerBasedTask(DirectTask):
    """Task assembled from declarative Action/Observation/Termination/Reward managers."""

    def __init__(
        self,
        cfg: DirectTaskCfg | None = None,
        robot_spec: RobotSpec | None = None,
        *,
        control_dt: float = 1.0,
        batch_size: int = 1,
        device: str | torch.device = "cpu",
        command_source: CommandSource | None = None,
        cfg_factory: Callable[[RobotSpec], DirectTaskCfg] | None = None,
        task_config: DirectTaskConfig | None = None,
        observation_shapes: ObservationShapeTable | None = None,
        extra_field_widths: Mapping[str, int] | None = None,
    ) -> None:
        if cfg is not None and cfg_factory is not None:
            raise ConfigError(
                "ManagerBasedTask accepts only one of cfg or cfg_factory",
                code="CONFIG_OUT_OF_RANGE",
                path="cfg",
            )
        if cfg is None and cfg_factory is None:
            raise ConfigError(
                "ManagerBasedTask requires cfg or cfg_factory",
                code="CONFIG_MISSING_FIELD",
                path="cfg",
            )
        initial = cfg.task if cfg is not None else task_config if task_config is not None else DirectTaskConfig()
        super().__init__(
            initial,
            robot_spec=robot_spec,
            control_dt=control_dt,
            batch_size=batch_size,
            device=device,
            command_source=command_source,
            observation_shapes=observation_shapes,
            extra_field_widths=extra_field_widths,
        )
        self._cfg = cfg
        self._cfg_factory = cfg_factory
        self._actions: ActionManager | None = None
        self._observations: ObservationManager | None = None
        self._terminations: TerminationManager | None = None
        self._rewards: RewardManager | None = None
        self._noise_generator: torch.Generator | None = None
        if robot_spec is not None:
            self.load_managers(robot_spec, observation_shapes)

    @property
    def num_actions(self) -> int:
        """Return the policy action width from the assembled ActionManager."""

        if self._actions is not None:
            return self._actions.policy_width
        return super().num_actions

    def use_command_source(self, source: CommandSource) -> None:
        """Replace the command publisher before the observation plan is assembled."""

        if self._observations is not None:
            raise RuntimeError("command source is fixed once the task is assembled")
        super().use_command_source(source)

    def _on_robot_spec_bound(
        self,
        robot_spec: RobotSpec,
        observation_shapes: ObservationShapeTable | None,
    ) -> None:
        self.load_managers(robot_spec, observation_shapes)

    def load_managers(
        self,
        robot_spec: RobotSpec,
        observation_shapes: ObservationShapeTable | None,
    ) -> None:
        """Assemble managers in fixed order: action → observation → termination → reward."""

        if observation_shapes is None:
            raise ConfigError(
                "ManagerBasedTask requires the UE observation shape table before binding RobotSpec",
                code="ROBOT_OBSERVATION_SHAPE_MISSING",
                path="robot.observation_shapes",
            )
        if self._cfg is not None:
            cfg = self._cfg
        elif self._cfg_factory is not None:
            cfg = self._cfg_factory(robot_spec)
        else:
            raise ConfigError(
                "ManagerBasedTask requires cfg or cfg_factory",
                code="CONFIG_MISSING_FIELD",
                path="cfg",
            )
        self._cfg = cfg
        self.robot_spec = robot_spec
        self.observation_shapes = observation_shapes
        self._actions = ActionManager(cfg.actions, robot_spec)
        declared = self._commands.channels()
        command_channels = {name: int(width) for name, width in declared.items()}
        self._observations = ObservationManager(
            cfg.observations,
            robot_spec,
            policy_width=self._actions.policy_width,
            observation_shapes=observation_shapes,
            command_channels=command_channels or None,
            extra_field_widths=self._extra_field_widths,
        )
        if self._noise_generator is not None:
            self._observations.enable_corruption(self._noise_generator)
        self._terminations = TerminationManager(cfg.terminations, robot_spec)
        self._rewards = RewardManager(
            cfg.rewards,
            robot_spec,
            batch_size=self._batch_size,
            device=self._device,
        )
        self._refresh_schema_config()

    def preprocess_actions(
        self,
        policy_actions: torch.Tensor,
        raw_state: Mapping[str, torch.Tensor],
    ) -> PhysicalCommandBatch:
        del raw_state
        actions_mgr = self._require_actions()
        actions = actions_mgr.process(policy_actions)
        packed = torch.cat(
            [actions[name] for name in actions_mgr.plan.command_fields],
            dim=-1,
        )
        if packed.shape[-1] != actions_mgr.policy_width:
            raise ConfigError(
                "packed actuator command width does not match policy_width",
                code="CONFIG_OUT_OF_RANGE",
                path="preprocess_actions",
            )
        return PhysicalCommandBatch({ROBOT_ACTUATOR_TARGET_FIELD: packed})

    def build_observations(
        self,
        raw_state: Mapping[str, torch.Tensor],
        state_valid: torch.Tensor,
        previous_policy_actions: torch.Tensor,
        control_frame_dt: torch.Tensor | None = None,
        episode_elapsed_s: torch.Tensor | None = None,
    ) -> Mapping[str, torch.Tensor]:
        del state_valid
        obs_mgr = self._require_observations()
        if control_frame_dt is None and any(op.op == "control_frame_dt" for op in obs_mgr.runtime_plan.ops):
            control_frame_dt = torch.full(
                (previous_policy_actions.shape[0],),
                self.control_dt,
                dtype=previous_policy_actions.dtype,
                device=previous_policy_actions.device,
            )
        if episode_elapsed_s is None and any(op.op == "phase_clock" for op in obs_mgr.runtime_plan.ops):
            episode_elapsed_s = torch.zeros(
                (previous_policy_actions.shape[0],),
                dtype=torch.float64,
                device=previous_policy_actions.device,
            )
        self.refresh_command(raw_state)
        return obs_mgr.compute_raw(
            raw_state,
            self._commands.current(),
            previous_action=previous_policy_actions,
            control_frame_dt=(None if control_frame_dt is None else control_frame_dt.reshape(-1, 1)),
            episode_elapsed_s=(None if episode_elapsed_s is None else episode_elapsed_s.reshape(-1, 1)),
        )

    def enable_observation_corruption(self, generator: torch.Generator) -> None:
        """Enable training-only observation noise on the assembled ObservationManager."""

        self._noise_generator = generator
        if self._observations is not None:
            self._observations.enable_corruption(generator)

    def compute_terminations(self, context: StepContext) -> TerminationResult:
        """Evaluate this Task's TerminationManager."""

        if self._terminations is None:
            raise RuntimeError("ManagerBasedTask must bind RobotSpec before termination evaluation")
        return self._terminations.compute(context)

    def compute_rewards(
        self,
        context: StepContext,
        terminations: TerminationResult,
    ) -> torch.Tensor:
        """Evaluate this Task's RewardManager."""

        return self._require_rewards().compute(self.context_with_command(context), terminations)

    def capture_reward_terms(self, enabled: bool) -> None:
        """Toggle per-term reward value capture for step diagnostics."""

        if self._rewards is not None:
            self._rewards.capture_step_values = bool(enabled)

    def debug_reward_terms(self) -> Mapping[str, torch.Tensor] | None:
        """Return per-term reward values captured during the last compute_rewards call."""

        if self._rewards is None:
            return None
        return self._rewards.debug_step_values

    def episode_reward_log(self, reset_mask: torch.Tensor) -> dict[str, float]:
        """Pop episode-summed reward metrics for rows reset in ``reset_mask``."""

        if self._rewards is None:
            return {}
        return dict(self._rewards.episode_log(reset_mask))

    def on_reset(
        self,
        reset_mask: torch.Tensor,
        post_reset_values: Mapping[str, torch.Tensor],
    ) -> dict[str, Any]:
        """Notify task-owned managers after selected Slots enter post-reset state."""

        extras = dict(super().on_reset(reset_mask, post_reset_values) or {})
        if self._actions is not None:
            extras.update(self._actions.reset(reset_mask))
        if self._observations is not None:
            extras.update(self._observations.reset(reset_mask))
        if self._terminations is not None:
            extras.update(self._terminations.reset(reset_mask))
        if self._rewards is not None:
            extras.update(self._rewards.reset(reset_mask))
        return extras

    @property
    def _managers_ready(self) -> bool:
        return (
            self._actions is not None
            and self._observations is not None
            and self._terminations is not None
            and self._rewards is not None
        )

    def _policy_overrides(self) -> tuple[str, ...]:
        """Identify custom hooks that prevent proving equivalence to the compiled plans."""
        cls = type(self)
        return tuple(
            name
            for name, changed in (
                ("preprocess_actions", cls.preprocess_actions is not ManagerBasedTask.preprocess_actions),
                ("build_observations", cls.build_observations is not ManagerBasedTask.build_observations),
                ("observation_plan", cls.observation_plan is not ManagerBasedTask.observation_plan),
                ("action_plan", cls.action_plan is not ManagerBasedTask.action_plan),
                ("capabilities", cls.capabilities is not ManagerBasedTask.capabilities),
            )
            if changed
        )

    @property
    def clean_export_declarations(self) -> tuple[ObservationPlan, ActionPlan, ControlInterface] | None:
        """Collect the optional export contract inputs without enabling live export.

        Recording these declarations does not certify the live, noisy policy.
        Custom Python execution, plans or capability checks cannot be inferred.
        """
        if not self._managers_ready or self._policy_overrides():
            return None
        if self._cfg is None or self._cfg.control_interface is None:
            return None
        return self.observation_plan, self.action_plan, self.control_interface

    @property
    def capabilities(self) -> TaskCapabilities:
        """Report train/evaluate/export support for the live ManagerBasedTask."""
        if not self._managers_ready:
            return TaskCapabilities(
                train=TaskCapability(
                    CapabilityStatus.UNKNOWN,
                    "Manager declarations require binding to the Worker RobotSpec before they can be checked",
                ),
                evaluate=TaskCapability(
                    CapabilityStatus.UNKNOWN,
                    "Manager declarations require binding to the Worker RobotSpec before they can be checked",
                ),
                export=TaskCapability(
                    CapabilityStatus.UNKNOWN,
                    "observation/action plans are checked after binding the Worker RobotSpec",
                ),
            )

        runtime_capability = TaskCapability(CapabilityStatus.SUPPORTED)
        if overrides := self._policy_overrides():
            plan_capability = TaskCapability(
                CapabilityStatus.UNKNOWN,
                f"Python override(s) {', '.join(overrides)} may differ from Manager plans; "
                "plan equivalence is not established",
            )
        elif self._require_observations().corruption_enabled:
            plan_capability = TaskCapability(
                CapabilityStatus.UNKNOWN,
                "training-only observation corruption is enabled; disable corruption before export",
            )
        else:
            plan_capability = TaskCapability(CapabilityStatus.SUPPORTED)
        return TaskCapabilities(
            train=runtime_capability,
            evaluate=runtime_capability,
            export=plan_capability,
        )

    def _require_actions(self) -> ActionManager:
        if self._actions is None:
            raise RuntimeError("ManagerBasedTask must bind RobotSpec before action use")
        return self._actions

    def _require_observations(self) -> ObservationManager:
        if self._observations is None:
            raise RuntimeError("ManagerBasedTask must bind RobotSpec before observation use")
        return self._observations

    def _require_rewards(self) -> RewardManager:
        if self._rewards is None:
            raise RuntimeError("ManagerBasedTask must bind RobotSpec before reward use")
        return self._rewards

    @property
    def reward_manager(self) -> RewardManager | None:
        """Return the assembled RewardManager, if any."""

        return self._rewards

    @property
    def termination_manager(self) -> TerminationManager | None:
        """Return the assembled TerminationManager, if any."""

        return self._terminations

    @property
    def observation_plan(self) -> ObservationPlan:
        """Return the assembled policy observation plan."""

        return self._require_observations().plan

    @property
    def action_plan(self) -> ActionPlan:
        """Return the assembled physical action plan."""

        return self._require_actions().plan

    @property
    def control_interface(self) -> ControlInterface:
        """Return the declarative game-facing control interface for export."""

        if self._cfg is not None and self._cfg.control_interface is not None:
            return self._cfg.control_interface
        raise ConfigError(
            "ManagerBasedTask must declare DirectTaskCfg.control_interface before export",
            code="MISSING_CONTROL_INTERFACE",
            path="control_interface",
        )


__all__ = ["ManagerBasedTask", "ManagerBasedTaskCfg"]
