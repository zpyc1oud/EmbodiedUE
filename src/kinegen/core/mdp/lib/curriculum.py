"""Curriculum terms shared across tasks (terrain progression & parameter scheduling)."""

from __future__ import annotations

import math
from collections.abc import Callable, Mapping
from typing import Any, Protocol

import torch

from kinegen.core.mdp.managers.curriculum import CurriculumStep, CurriculumTerm, TerrainCurriculum
from kinegen.errors import ConfigError

_STATE_FIELDS = {
    "levels",
    "previous_xy",
    "elapsed",
    "commanded_distance",
    "progress",
    "rollover_rng_state",
}


class RewardWeightMutable(Protocol):
    """Minimal manager surface needed by :class:`ModifyRewardWeightTerm`."""

    def term_weight(self, name: str) -> float: ...
    def set_term_weight(self, name: str, weight: float) -> None: ...


class TermParamMutable(Protocol):
    """Minimal manager surface needed by :class:`ModifyTermCfgTerm`."""

    def set_term_param(self, term_name: str, param_name: str, value: Any) -> None: ...


class TerrainLevelTerm(CurriculumTerm):
    """Advance terrain levels from command-direction progress (Isaac Lab ``terrain_levels_vel``).

    Wraps :class:`TerrainCurriculum` so the same promote/demote/cap rules live behind
    the curriculum-manager seam. Every valid transition adds the root's
    horizontal displacement projected on the commanded direction, which is the
    body-frame command rotated by the root heading at the end of the
    transition. Log keys under a manager name of ``terrain`` match the
    pre-migration ``Curriculum/terrain/...`` namespace.
    """

    def __init__(
        self,
        *,
        num_levels: int,
        num_envs: int,
        terrain_size_x: float,
        device: str | torch.device = "cpu",
        reachable_promotion_fraction: float = 0.8,
        seed: int = 0,
    ) -> None:
        self._device = torch.device(device)
        self._curriculum = TerrainCurriculum(
            num_levels=num_levels,
            num_envs=num_envs,
            terrain_size_x=terrain_size_x,
            reachable_promotion_fraction=reachable_promotion_fraction,
            seed=seed,
        )
        self._previous_xy = torch.zeros((num_envs, 2), dtype=torch.float32, device=self._device)
        self._elapsed = torch.zeros(num_envs, dtype=torch.float32, device=self._device)
        self._commanded_distance = torch.zeros(num_envs, dtype=torch.float32, device=self._device)
        self._progress = torch.zeros(num_envs, dtype=torch.float32, device=self._device)

    def levels(self) -> torch.Tensor:
        return torch.tensor(self._curriculum.levels, dtype=torch.uint16, device=self._device)

    def elapsed(self) -> torch.Tensor:
        return self._elapsed.clone()

    def commanded_distances(self) -> torch.Tensor:
        return self._commanded_distance.clone()

    def progress(self) -> torch.Tensor:
        return self._progress.clone()

    def update(self, step: CurriculumStep) -> Mapping[str, torch.Tensor | float]:
        completed = step.terminated | step.truncated
        completed_episode_level: float | None = None
        if bool(completed.any()):
            completed_levels = self.levels()[completed].to(dtype=torch.float32)
            completed_episode_level = float(completed_levels.mean().item())
        transition_dt = float(step.transition_dt)
        if not math.isfinite(transition_dt) or transition_dt <= 0.0:
            raise ValueError("CurriculumStep transition_dt must be finite and positive")
        command = step.command_velocity
        num_envs = self._curriculum.num_envs
        if not isinstance(command, torch.Tensor) or command.shape != (num_envs, 2):
            raise ValueError("CurriculumStep command_velocity must be a tensor of shape (num_envs, 2)")
        command = command.to(device=self._device, dtype=torch.float32)
        if not bool(torch.isfinite(command).all()):
            raise ValueError("CurriculumStep command_velocity must be finite")
        valid = step.state_valid.to(device=self._device, dtype=torch.bool).reshape(-1)
        speed = torch.linalg.vector_norm(command, dim=1)
        self._elapsed[valid] += transition_dt
        self._commanded_distance[valid] += speed[valid] * transition_dt
        pose = self._body_pose(step.transition_state)
        if pose is not None:
            xy = pose[:, :2]
            moving = speed > 0.0
            direction = torch.zeros_like(command)
            direction[moving] = command[moving] / speed[moving].unsqueeze(1)
            heading = _heading(pose[:, 3:7])
            cos_heading, sin_heading = heading.cos(), heading.sin()
            world_direction = torch.stack(
                (
                    cos_heading * direction[:, 0] - sin_heading * direction[:, 1],
                    sin_heading * direction[:, 0] + cos_heading * direction[:, 1],
                ),
                dim=1,
            )
            advanced = ((xy - self._previous_xy) * world_direction).sum(dim=1)
            self._progress[valid] += advanced[valid]
            self._previous_xy[valid] = xy[valid]
        eligible = completed & step.state_valid
        if bool(eligible.any()):
            reset_ids = torch.nonzero(eligible, as_tuple=False).flatten().tolist()
            self._curriculum.update(
                reset_ids,
                self._progress[eligible].to(device="cpu").tolist(),
                self._commanded_distance[eligible].to(device="cpu").tolist(),
            )
        metrics: dict[str, torch.Tensor | float] = {
            "next_level": float(self.levels().to(dtype=torch.float32).mean().item()),
        }
        if completed_episode_level is not None:
            metrics["completed_episode_level"] = completed_episode_level
        return metrics

    def reset(
        self,
        reset_mask: torch.Tensor,
        post_reset_state: Mapping[str, torch.Tensor],
    ) -> None:
        pose = self._body_pose(post_reset_state)
        if pose is not None:
            self._previous_xy[reset_mask] = pose[reset_mask, :2]
        self._elapsed[reset_mask] = 0.0
        self._commanded_distance[reset_mask] = 0.0
        self._progress[reset_mask] = 0.0

    def state_dict(self) -> Mapping[str, object]:
        return {
            "levels": list(self._curriculum.levels),
            "previous_xy": self._previous_xy.detach().cpu().tolist(),
            "elapsed": self._elapsed.detach().cpu().tolist(),
            "commanded_distance": self._commanded_distance.detach().cpu().tolist(),
            "progress": self._progress.detach().cpu().tolist(),
            "rollover_rng_state": self._curriculum.rollover_state(),
        }

    def load_state_dict(self, state: Mapping[str, object]) -> None:
        if set(state) != _STATE_FIELDS:
            raise ValueError("TerrainLevelTerm checkpoint fields are invalid")
        num_envs = self._curriculum.num_envs
        levels = state["levels"]
        previous_xy = state["previous_xy"]
        if not isinstance(levels, list) or len(levels) != num_envs:
            raise ValueError("TerrainLevelTerm levels length does not match num_envs")
        if any(type(level) is not int for level in levels):
            raise ValueError("TerrainLevelTerm levels must be ints")
        if any(not 0 <= int(level) < self._curriculum.num_levels for level in levels):
            raise ValueError("TerrainLevelTerm levels are outside the configured range")
        if not isinstance(previous_xy, list) or len(previous_xy) != num_envs:
            raise ValueError("TerrainLevelTerm previous_xy length does not match num_envs")
        self._curriculum.load_levels([int(level) for level in levels])
        rollover_rng_state = state["rollover_rng_state"]
        if not isinstance(rollover_rng_state, tuple):
            raise ValueError("TerrainLevelTerm rollover state is invalid")
        self._curriculum.load_rollover_state(rollover_rng_state)
        self._previous_xy = torch.tensor(previous_xy, dtype=torch.float32, device=self._device)
        elapsed = _finite_values(state["elapsed"], num_envs, non_negative=True)
        if elapsed is None:
            raise ValueError("TerrainLevelTerm elapsed state is invalid")
        commanded_distance = _finite_values(state["commanded_distance"], num_envs, non_negative=True)
        if commanded_distance is None:
            raise ValueError("TerrainLevelTerm commanded distance state is invalid")
        progress = _finite_values(state["progress"], num_envs, non_negative=False)
        if progress is None:
            raise ValueError("TerrainLevelTerm progress state is invalid")
        self._elapsed = torch.tensor(elapsed, dtype=torch.float32, device=self._device)
        self._commanded_distance = torch.tensor(commanded_distance, dtype=torch.float32, device=self._device)
        self._progress = torch.tensor(progress, dtype=torch.float32, device=self._device)

    @staticmethod
    def _body_pose(values: Mapping[str, torch.Tensor]) -> torch.Tensor | None:
        pose_names = [name for name in values if name.endswith(".body_pose")]
        if len(pose_names) != 1:
            return None
        pose = values[pose_names[0]].reshape(values[pose_names[0]].shape[0], -1)
        if pose.shape[1] < 7:
            return None
        return pose


class MapTerrainLevels(TerrainLevelTerm):
    """Isaac Lab terrain_levels_vel using tile-local root poses and a fixed command horizon."""

    def __init__(
        self,
        *,
        num_envs: int,
        num_levels: int,
        terrain_size_x: float,
        max_episode_length_s: float,
        pose_field: str,
        max_init_terrain_level: int,
        completion: Callable[[torch.Tensor], torch.Tensor] | None = None,
        device: str | torch.device = "cpu",
        seed: int = 0,
    ) -> None:
        if not math.isfinite(max_episode_length_s) or max_episode_length_s <= 0:
            raise ValueError("episode length must be finite and positive")
        if not 0 <= max_init_terrain_level < num_levels:
            raise ValueError("initial level outside terrain rows")
        super().__init__(
            num_levels=num_levels, num_envs=num_envs, terrain_size_x=terrain_size_x, device=device, seed=seed
        )
        self.completion = completion
        self.duration = max_episode_length_s
        self.pose_field = pose_field
        self._curriculum.load_levels(
            torch.randint(
                max_init_terrain_level + 1, (num_envs,), generator=torch.Generator().manual_seed(seed)
            ).tolist()
        )

    def update(self, step: CurriculumStep) -> dict[str, float]:
        ids = (step.state_valid & (step.terminated | step.truncated)).nonzero().flatten()
        xy = step.transition_state[self.pose_field][ids, :2]
        distance = torch.linalg.vector_norm(xy, dim=1)
        up = (
            distance > self._curriculum.terrain_size_x / 2
            if self.completion is None
            else self.completion(xy) & ~step.terminated[ids]
        )
        down = ~up & (distance < 0.5 * self.duration * torch.linalg.vector_norm(step.command_velocity[ids], dim=1))
        for slot, promote, demote in zip(ids.tolist(), up.tolist(), down.tolist(), strict=True):
            self._curriculum.advance(slot, move_up=promote, move_down=demote)
        return {
            "next_level": float(self.levels().float().mean()),
            "promoted": float(up.sum()),
            "demoted": float(down.sum()),
        }


class ModifyRewardWeightTerm(CurriculumTerm):
    """Schedule a named reward term's weight by step threshold or linear ramp.

    Supports two mutually exclusive modes:
    - **Step threshold**: pass ``num_steps`` and ``weight``; once the update
      counter reaches ``num_steps``, the term weight switches to ``weight``.
    - **Linear interpolation**: pass ``start_step``, ``end_step``,
      ``start_weight``, and ``end_weight``; linearly interpolates between
      ``start_weight`` and ``end_weight`` over ``[start_step, end_step]``.
    """

    def __init__(
        self,
        *,
        reward_manager: RewardWeightMutable,
        term_name: str,
        num_steps: int | None = None,
        weight: float | None = None,
        start_step: int | None = None,
        end_step: int | None = None,
        start_weight: float | None = None,
        end_weight: float | None = None,
    ) -> None:
        if not term_name:
            raise ConfigError(
                "term_name must be non-empty",
                code="CONFIG_OUT_OF_RANGE",
                path="term_name",
            )
        threshold_mode = num_steps is not None or weight is not None
        linear_mode = any(v is not None for v in (start_step, end_step, start_weight, end_weight))
        if threshold_mode == linear_mode:
            raise ConfigError(
                "specify either (num_steps, weight) or (start_step, end_step, start_weight, end_weight)",
                code="CONFIG_OUT_OF_RANGE",
                path="schedule",
            )
        self._reward_manager = reward_manager
        self._term_name = term_name
        self._step_count = 0
        self._initial_weight = float(reward_manager.term_weight(term_name))
        if threshold_mode:
            if num_steps is None or weight is None or num_steps < 0 or not math.isfinite(weight):
                raise ConfigError(
                    "threshold schedule requires non-negative num_steps and finite weight",
                    code="CONFIG_OUT_OF_RANGE",
                    path="schedule",
                )
            self._mode = "threshold"
            self._num_steps = int(num_steps)
            self._target_weight = float(weight)
            self._start_step = 0
            self._end_step = 0
            self._start_weight = self._initial_weight
            self._end_weight = float(weight)
        else:
            if (
                start_step is None
                or end_step is None
                or start_weight is None
                or end_weight is None
                or start_step < 0
                or end_step <= start_step
                or not math.isfinite(start_weight)
                or not math.isfinite(end_weight)
            ):
                raise ConfigError(
                    "linear schedule requires 0 <= start_step < end_step and finite start/end weights",
                    code="CONFIG_OUT_OF_RANGE",
                    path="schedule",
                )
            self._mode = "linear"
            self._num_steps = 0
            self._target_weight = float(end_weight)
            self._start_step = int(start_step)
            self._end_step = int(end_step)
            self._start_weight = float(start_weight)
            self._end_weight = float(end_weight)

    @property
    def step_count(self) -> int:
        return self._step_count

    def _compute_weight(self, step_count: int) -> float:
        if self._mode == "threshold":
            return self._target_weight if step_count >= self._num_steps else self._initial_weight
        if step_count <= self._start_step:
            return self._start_weight
        if step_count >= self._end_step:
            return self._end_weight
        alpha = (step_count - self._start_step) / (self._end_step - self._start_step)
        return self._start_weight + alpha * (self._end_weight - self._start_weight)

    def update(self, step: CurriculumStep) -> Mapping[str, torch.Tensor | float]:
        del step
        self._step_count += 1
        current = self._compute_weight(self._step_count)
        self._reward_manager.set_term_weight(self._term_name, current)
        return {"weight": current}

    def state_dict(self) -> Mapping[str, object]:
        return {"step_count": self._step_count}

    def load_state_dict(self, state: Mapping[str, object]) -> None:
        if set(state) != {"step_count"} or type(state["step_count"]) is not int or state["step_count"] < 0:
            raise ValueError("ModifyRewardWeightTerm checkpoint state is invalid")
        self._step_count = int(state["step_count"])
        self._reward_manager.set_term_weight(self._term_name, self._compute_weight(self._step_count))


class ModifyTermCfgTerm(CurriculumTerm):
    """Generic parameter scheduler for any manager exposing ``set_term_param``.

    Supports step-threshold, linear float interpolation, or a custom callable
    ``schedule(step_count: int) -> Any``.
    """

    def __init__(
        self,
        *,
        manager: TermParamMutable,
        term_name: str,
        param_name: str,
        num_steps: int | None = None,
        value: Any = None,
        initial_value: Any = None,
        start_step: int | None = None,
        end_step: int | None = None,
        start_value: float | None = None,
        end_value: float | None = None,
        schedule: Callable[[int], Any] | None = None,
    ) -> None:
        if not term_name or not param_name:
            raise ConfigError(
                "term_name and param_name must be non-empty",
                code="CONFIG_OUT_OF_RANGE",
                path="term_name",
            )
        threshold_mode = num_steps is not None
        linear_mode = any(v is not None for v in (start_step, end_step, start_value, end_value))
        callable_mode = schedule is not None
        if sum((threshold_mode, linear_mode, callable_mode)) != 1:
            raise ConfigError(
                "specify exactly one of threshold (num_steps, value), linear (start/end), or schedule callable",
                code="CONFIG_OUT_OF_RANGE",
                path="schedule",
            )
        self._manager = manager
        self._term_name = term_name
        self._param_name = param_name
        self._step_count = 0
        self._schedule_fn: Callable[[int], Any]
        if callable_mode:
            assert schedule is not None
            self._schedule_fn = schedule
        elif threshold_mode:
            if num_steps is None or num_steps < 0:
                raise ConfigError(
                    "num_steps must be non-negative",
                    code="CONFIG_OUT_OF_RANGE",
                    path="num_steps",
                )
            threshold = int(num_steps)
            target_value = value
            init_val = initial_value

            def _threshold_fn(step_count: int) -> Any:
                return target_value if step_count >= threshold else init_val

            self._schedule_fn = _threshold_fn
        else:
            if (
                start_step is None
                or end_step is None
                or start_value is None
                or end_value is None
                or start_step < 0
                or end_step <= start_step
                or not math.isfinite(start_value)
                or not math.isfinite(end_value)
            ):
                raise ConfigError(
                    "linear schedule requires 0 <= start_step < end_step and finite start/end values",
                    code="CONFIG_OUT_OF_RANGE",
                    path="schedule",
                )
            s_step, e_step = int(start_step), int(end_step)
            s_val, e_val = float(start_value), float(end_value)

            def _linear_fn(step_count: int) -> float:
                if step_count <= s_step:
                    return s_val
                if step_count >= e_step:
                    return e_val
                alpha = (step_count - s_step) / (e_step - s_step)
                return s_val + alpha * (e_val - s_val)

            self._schedule_fn = _linear_fn

    @property
    def step_count(self) -> int:
        return self._step_count

    def update(self, step: CurriculumStep) -> Mapping[str, torch.Tensor | float]:
        del step
        self._step_count += 1
        val = self._schedule_fn(self._step_count)
        if val is not None:
            self._manager.set_term_param(self._term_name, self._param_name, val)
        if isinstance(val, (int, float)) and not isinstance(val, bool):
            return {self._param_name: float(val)}
        return {}

    def state_dict(self) -> Mapping[str, object]:
        return {"step_count": self._step_count}

    def load_state_dict(self, state: Mapping[str, object]) -> None:
        if set(state) != {"step_count"} or type(state["step_count"]) is not int or state["step_count"] < 0:
            raise ValueError("ModifyTermCfgTerm checkpoint state is invalid")
        self._step_count = int(state["step_count"])
        val = self._schedule_fn(self._step_count)
        if val is not None:
            self._manager.set_term_param(self._term_name, self._param_name, val)


modify_reward_weight = ModifyRewardWeightTerm
modify_term_cfg = ModifyTermCfgTerm


def _heading(quat_xyzw: torch.Tensor) -> torch.Tensor:
    x, y, z, w = quat_xyzw.unbind(dim=1)
    return torch.atan2(2.0 * (w * z + x * y), 1.0 - 2.0 * (y.square() + z.square()))


def _finite_values(value: object, length: int, *, non_negative: bool) -> list[float] | None:
    if not isinstance(value, list) or len(value) != length:
        return None
    if any(
        not isinstance(item, (int, float)) or not math.isfinite(float(item)) or (non_negative and float(item) < 0.0)
        for item in value
    ):
        return None
    return [float(item) for item in value]


__all__ = [
    "MapTerrainLevels",
    "ModifyRewardWeightTerm",
    "ModifyTermCfgTerm",
    "RewardWeightMutable",
    "TermParamMutable",
    "TerrainLevelTerm",
    "modify_reward_weight",
    "modify_term_cfg",
]
