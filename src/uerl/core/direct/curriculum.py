"""Backward-compatible re-exports for curriculum manager types.

Canonical implementation lives in :mod:`uerl.core.mdp.managers.curriculum`.
"""

from __future__ import annotations

from uerl.core.mdp.managers.curriculum import (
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
