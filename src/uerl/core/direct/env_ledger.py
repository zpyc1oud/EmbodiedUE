"""Own episode counters, action timing, decimation RNG, and terrain levels for UERLDirectEnv."""

from __future__ import annotations

from collections.abc import Mapping
from typing import Any, cast

import torch

from ...errors import SessionError
from ..config import ResolvedRunConfig
from .curriculum import CurriculumManager

_DEFAULT_PHYSICS_DT = 1.0 / 60.0
_DECIMATION_STREAM_SALT = 0x5EEDDEC1A7E


class DirectEnvLedger:
    """Cohesive bookkeeping collaborator for ``UERLDirectEnv`` episode and timing state."""

    def __init__(
        self,
        *,
        num_envs: int,
        device: torch.device,
        resolved_config: ResolvedRunConfig | None,
        curriculum_manager: CurriculumManager | None,
        initial_terrain_level: int | None,
    ) -> None:
        self.num_envs = num_envs
        self.device = device
        worker_config = None if resolved_config is None else resolved_config.worker
        self.physics_dt = float(_DEFAULT_PHYSICS_DT if worker_config is None else worker_config.physics_dt)
        configured_decimation = (1, 1) if worker_config is None else worker_config.decimation
        self.decimation_range = (int(configured_decimation[0]), int(configured_decimation[1]))

        stream_seed = ((0 if worker_config is None else int(worker_config.run_seed)) ^ _DECIMATION_STREAM_SALT) & (
            (1 << 63) - 1
        )
        self.decimation_generator = torch.Generator(device="cpu")
        self.decimation_generator.manual_seed(stream_seed)

        self.action_interval_dt = torch.full(
            (num_envs,),
            self.min_control_dt,
            dtype=torch.float32,
            device=device,
        )
        terrain_config = resolved_config.worker.terrain_config if resolved_config is not None else {}
        self.terrain_enabled = bool(terrain_config)
        self.terrain_levels = self._resolve_initial_terrain_levels(
            terrain_config=terrain_config,
            curriculum_manager=curriculum_manager,
            initial_terrain_level=initial_terrain_level,
        )
        self.episode_return = torch.zeros(num_envs, dtype=torch.float32, device=device)
        self.episode_length_buf = torch.zeros(num_envs, dtype=torch.long, device=device)
        self.episode_solver_steps = torch.zeros(num_envs, dtype=torch.int64, device=device)
        self.all_slot_ids = torch.arange(num_envs, dtype=torch.int64, device=device)
        self.previous_policy_actions = torch.zeros((num_envs, 0), dtype=torch.float32, device=device)

    @property
    def min_control_dt(self) -> float:
        """Shortest physical control window negotiated for this Session."""

        return self.physics_dt * self.decimation_range[0]

    def bind_action_dim(self, num_actions: int) -> None:
        """Allocate the previous-action buffer once task action width is known."""

        self.previous_policy_actions = torch.zeros(
            (self.num_envs, num_actions),
            dtype=torch.float32,
            device=self.device,
        )

    def episode_elapsed_s(self) -> torch.Tensor:
        """Return elapsed episode duration in seconds for every Slot."""

        return self.episode_solver_steps.to(dtype=torch.float64) * self.physics_dt

    def sample_step_decimation(self) -> int:
        """Sample one inclusive decimation range value shared by all Slots."""

        minimum, maximum = self.decimation_range
        if minimum == maximum:
            return minimum
        return int(
            torch.randint(
                minimum,
                maximum + 1,
                (),
                generator=self.decimation_generator,
                device="cpu",
            ).item()
        )

    def advance_step(self, step_decimation: int) -> torch.Tensor:
        """Increment episode step and solver counters and return elapsed seconds."""

        self.episode_length_buf += 1
        self.episode_solver_steps += step_decimation
        return self.episode_elapsed_s()

    def reset_all(self) -> None:
        """Zero all episode, return, action, and timing buffers across every Slot."""

        self.episode_length_buf.zero_()
        self.episode_solver_steps.zero_()
        self.episode_return.zero_()
        self.previous_policy_actions.zero_()
        self.action_interval_dt.fill_(self.min_control_dt)

    def reset_masked(
        self,
        reset_mask: torch.Tensor,
        *,
        next_policy_actions: torch.Tensor,
        next_action_interval_dt: torch.Tensor,
    ) -> None:
        """Zero episode buffers strictly for Slots selected by ``reset_mask``."""

        self.episode_length_buf[reset_mask] = 0
        self.episode_solver_steps[reset_mask] = 0
        self.episode_return[reset_mask] = 0.0
        next_policy_actions[reset_mask] = 0.0
        next_action_interval_dt[reset_mask] = self.min_control_dt

    def set_terrain_levels(self, levels: torch.Tensor, *, mask: torch.Tensor | None = None) -> None:
        """Replace all or masked Slot terrain levels."""

        if mask is None:
            self.terrain_levels = levels.to(device=self.device, dtype=torch.uint16)
            return
        merged = self.terrain_levels.to(dtype=torch.int64)
        merged[mask] = levels.to(device=self.device, dtype=torch.int64)[mask]
        self.terrain_levels = merged.to(dtype=torch.uint16)

    def apply_terrain_event_levels(self, response: Mapping[str, Any]) -> None:
        """Merge Worker-selected pre-generated terrain tiers into local state."""

        levels = response.get("terrain_levels")
        if not isinstance(levels, list):
            return
        merged = self.terrain_levels.to(dtype=torch.int64)
        for item in levels:
            if not isinstance(item, Mapping):
                raise SessionError("terrain event response contains an invalid level row")
            slot_id = item.get("slot_id")
            level = item.get("level")
            if (
                not isinstance(slot_id, int)
                or isinstance(slot_id, bool)
                or not isinstance(level, int)
                or isinstance(level, bool)
                or not 0 <= slot_id < self.num_envs
            ):
                raise SessionError("terrain event response contains an invalid Slot level")
            merged[slot_id] = level
        self.terrain_levels = merged.to(dtype=torch.uint16)

    def random_state_dict(self) -> dict[str, object]:
        """Return the dedicated per-step decimation sampler state."""

        return {"step_decimation_generator": self.decimation_generator.get_state().clone()}

    def load_random_state_dict(self, state: Mapping[str, object]) -> None:
        """Restore the dedicated per-step decimation sampler state."""

        if set(state) != {"step_decimation_generator"}:
            raise ValueError("DirectEnv random state fields are invalid")
        generator_state = state["step_decimation_generator"]
        if not isinstance(generator_state, torch.Tensor) or generator_state.dtype != torch.uint8:
            raise ValueError("DirectEnv decimation generator state must be a uint8 tensor")
        self.decimation_generator.set_state(generator_state.detach().cpu())

    def _resolve_initial_terrain_levels(
        self,
        *,
        terrain_config: Mapping[str, Any],
        curriculum_manager: CurriculumManager | None,
        initial_terrain_level: int | None,
    ) -> torch.Tensor:
        manager_levels = None if curriculum_manager is None else curriculum_manager.terrain_levels()
        if initial_terrain_level is not None:
            if not self.terrain_enabled:
                raise SessionError("initial terrain level requires a terrain configuration")
            num_levels = cast(int, terrain_config["num_levels"])
            if not 0 <= initial_terrain_level < num_levels:
                raise SessionError("initial terrain level is outside the configured range")
            initial_levels: tuple[int, ...] = (initial_terrain_level,) * self.num_envs
        elif manager_levels is not None:
            initial_levels = tuple(int(level) for level in manager_levels.tolist())
        else:
            initial_levels = (0,) * self.num_envs
        return torch.tensor(initial_levels, dtype=torch.uint16, device=self.device)


__all__ = ["DirectEnvLedger"]
