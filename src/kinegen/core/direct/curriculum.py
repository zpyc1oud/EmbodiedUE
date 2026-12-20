"""Backward-compatible re-exports for curriculum manager types.

Canonical implementation lives in :mod:`kinegen.core.mdp.managers.curriculum`.
"""

from __future__ import annotations

from kinegen.core.mdp.managers.curriculum import (
    CurriculumManager,
    CurriculumStep,
    CurriculumTerm,
    TerrainCurriculum,
)

__all__ = [
    "CurriculumManager",
    "CurriculumStep",
    "CurriculumTerm",
    "TerrainCurriculum",
]
