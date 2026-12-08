"""Backend-agnostic RL training adapter protocol for EmbodiedUE."""

from __future__ import annotations

from collections.abc import Mapping
from typing import Any, Protocol

from ..core.config import ResolvedRunConfig


class TrainingBackend(Protocol):
    """Minimal contract separating ``uerl.training`` orchestration from a concrete RL library."""

    name: str

    def build_train_config(self, config: ResolvedRunConfig) -> dict[str, Any]:
        """Translate resolved run settings into a backend-specific training config dict."""
        ...

    def apply_runtime_overrides(self, train_config: dict[str, Any], *, debug_enabled: bool) -> dict[str, Any]:
        """Apply backend-specific debug or fast-path algorithm overrides in place."""
        ...

    def build_offline_export_vec_env(
        self,
        *,
        direct_env_stub: object,
        config: object,
        num_actions: int,
        observation_group_widths: Mapping[str, int],
        device: str,
    ) -> Any:
        """Build a minimal offline VecEnv stub for checkpoint export without UE."""
        ...
