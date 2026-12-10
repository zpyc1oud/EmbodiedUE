"""Observation manager: compile term declarations once; evaluate the shared plan.

``manager.plan`` is the object export must ship — training and deploy share the
same ``ObservationPlan`` instance (policy-only, strictly noise-free).
"""

from __future__ import annotations

from collections.abc import Mapping

import torch

from uerl.core.config.robot import RobotSpec
from uerl.core.direct.robot_observation import ObservationShapeTable
from uerl.core.mdp.compile_observation import compile_observation_plan
from uerl.core.mdp.executor import PlanExecutor, PlanInputs
from uerl.core.mdp.plan import ObservationPlan
from uerl.core.mdp.terms import (
    GaussianNoiseCfg,
    ObservationCfg,
    ObsNoiseCfg,
    UniformNoiseCfg,
)

from .base import ManagerBase

_NoiseSlice = tuple[int, int, ObsNoiseCfg]


class ObservationManager(ManagerBase):
    """Compile observation terms into a plan and evaluate it each control step."""

    def __init__(
        self,
        cfg: ObservationCfg,
        spec: RobotSpec,
        *,
        policy_width: int,
        observation_shapes: ObservationShapeTable,
        command_channels: Mapping[str, int] | None = None,
        extra_field_widths: Mapping[str, int] | None = None,
    ) -> None:
        self._term_names: tuple[str, ...] = tuple(
            f"{group_name}.{term_name}" for group_name, group_cfg in cfg.groups.items() for term_name in group_cfg.terms
        )
        self._runtime_plan = compile_observation_plan(
            cfg,
            spec,
            policy_width=policy_width,
            observation_shapes=observation_shapes,
            extra_field_widths=extra_field_widths,
        )
        # Export plan strictly contains only the deployable ``policy`` group
        # (never privileged groups such as ``critic``) and is always noise-free.
        if "policy" in cfg.groups and len(cfg.groups) > 1:
            policy_only_cfg = ObservationCfg(groups={"policy": cfg.groups["policy"]})
            self._plan = compile_observation_plan(
                policy_only_cfg,
                spec,
                policy_width=policy_width,
                observation_shapes=observation_shapes,
                extra_field_widths=extra_field_widths,
            )
        else:
            self._plan = self._runtime_plan
        self._executor = PlanExecutor(self._runtime_plan, command_channels=command_channels)
        self._noise_generator: torch.Generator | None = None
        self._noise_schedules = _build_noise_schedules(cfg, self._runtime_plan)

    @property
    def term_names(self) -> tuple[str, ...]:
        return self._term_names

    @property
    def plan(self) -> ObservationPlan:
        """Return the compiled policy-only, noise-free plan that export must ship unchanged."""

        return self._plan

    @property
    def runtime_plan(self) -> ObservationPlan:
        """Return the full runtime plan (including privileged training groups such as ``critic``)."""

        return self._runtime_plan

    @property
    def group_widths(self) -> Mapping[str, int]:
        return self._runtime_plan.group_widths

    @property
    def corruption_enabled(self) -> bool:
        """Return whether training-only observation noise is currently active."""

        return self._noise_generator is not None

    def enable_corruption(self, generator: torch.Generator | None) -> None:
        """Enable (or disable when ``None``) training-only noise on corrupted groups."""

        self._noise_generator = generator

    def compute(self, inputs: PlanInputs) -> Mapping[str, torch.Tensor]:
        groups = dict(self._executor.execute(inputs))
        return self._apply_noise(groups)

    def compute_raw(
        self,
        raw_state: Mapping[str, torch.Tensor],
        commands: Mapping[str, torch.Tensor],
        previous_action: torch.Tensor | None = None,
        control_frame_dt: torch.Tensor | None = None,
        episode_elapsed_s: torch.Tensor | None = None,
    ) -> dict[str, torch.Tensor]:
        """Evaluate the plan directly without allocating an intermediate PlanInputs wrapper."""

        groups = self._executor.execute_raw(
            raw_state,
            commands,
            previous_action=previous_action,
            control_frame_dt=control_frame_dt,
            episode_elapsed_s=episode_elapsed_s,
        )
        return self._apply_noise(groups)

    def reset(self, mask: torch.Tensor | None = None) -> None:
        """No-op: observation history was cancelled (ticket 10); kept for API stability."""

        del mask

    def _apply_noise(self, groups: dict[str, torch.Tensor]) -> dict[str, torch.Tensor]:
        generator = self._noise_generator
        if generator is None or not self._noise_schedules:
            return groups
        for group_name, schedule in self._noise_schedules.items():
            tensor = groups.get(group_name)
            if tensor is None:
                continue
            corrupted = tensor.clone()
            rows = int(tensor.shape[0])
            on_cpu = tensor.device.type == "cpu"
            for start, end, noise_cfg in schedule:
                draw = _sample_noise(rows, end - start, noise_cfg, tensor.dtype, generator)
                if not on_cpu:
                    draw = draw.to(device=tensor.device)
                if noise_cfg.operation == "add":
                    corrupted[:, start:end] += draw
                elif noise_cfg.operation == "scale":
                    corrupted[:, start:end] *= draw
                else:
                    corrupted[:, start:end] = draw
            groups[group_name] = corrupted
        return groups


def _build_noise_schedules(
    cfg: ObservationCfg,
    plan: ObservationPlan,
) -> dict[str, tuple[_NoiseSlice, ...]]:
    produced_widths = {op.output: op.width for op in plan.ops}
    term_noise: dict[str, ObsNoiseCfg] = {}
    for group in cfg.groups.values():
        for term_name, term_cfg in group.terms.items():
            if term_cfg.noise is not None:
                term_noise[term_name] = term_cfg.noise

    schedules: dict[str, tuple[_NoiseSlice, ...]] = {}
    for group_name, group in cfg.groups.items():
        if not group.enable_corruption:
            continue
        items: list[_NoiseSlice] = []
        offset = 0
        for member in plan.groups[group_name]:
            width = produced_widths[member]
            noise_cfg = group.terms[member].noise if member in group.terms else term_noise.get(member)
            if noise_cfg is not None and _is_active_noise(noise_cfg):
                items.append((offset, offset + width, noise_cfg))
            offset += width
        if items:
            schedules[group_name] = tuple(items)
    return schedules


def _is_active_noise(noise_cfg: ObsNoiseCfg) -> bool:
    if isinstance(noise_cfg, GaussianNoiseCfg):
        if noise_cfg.operation == "add":
            return noise_cfg.std > 0.0 or noise_cfg.mean != 0.0
        if noise_cfg.operation == "scale":
            return noise_cfg.std > 0.0 or noise_cfg.mean != 1.0
        return True
    if noise_cfg.operation == "add":
        return noise_cfg.n_min != 0.0 or noise_cfg.n_max != 0.0
    if noise_cfg.operation == "scale":
        return noise_cfg.n_min != 1.0 or noise_cfg.n_max != 1.0
    return True


def _sample_noise(
    rows: int,
    width: int,
    noise_cfg: ObsNoiseCfg,
    dtype: torch.dtype,
    generator: torch.Generator,
) -> torch.Tensor:
    draw = torch.empty((rows, width), dtype=dtype)
    if isinstance(noise_cfg, GaussianNoiseCfg):
        if noise_cfg.std == 0.0:
            draw.fill_(noise_cfg.mean)
        else:
            draw.normal_(mean=noise_cfg.mean, std=noise_cfg.std, generator=generator)
        return draw
    if isinstance(noise_cfg, UniformNoiseCfg):
        if noise_cfg.n_min == noise_cfg.n_max:
            draw.fill_(noise_cfg.n_min)
        else:
            draw.uniform_(noise_cfg.n_min, noise_cfg.n_max, generator=generator)
        return draw
    raise TypeError(f"unsupported noise config {type(noise_cfg).__name__}")


__all__ = ["ObservationManager"]
