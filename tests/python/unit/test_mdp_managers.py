"""Tests for the unified MDP ManagerBase hierarchy, CommandManager, and CurriculumManager re-exports."""

from __future__ import annotations

from collections.abc import Mapping

import torch

from uerl.core.direct import curriculum as direct_curriculum
from uerl.core.direct import task as direct_task
from uerl.core.mdp.managers import (
    ActionManager,
    CommandManager,
    CommandSource,
    CurriculumBindableCommandSource,
    CurriculumManager,
    CurriculumStep,
    CurriculumTerm,
    EmptyCommandSource,
    EventManager,
    ManagerBase,
    ObservationManager,
    RewardManager,
    TerminationManager,
    TerrainCurriculum,
)


class _FakeBindableCommandSource:
    """Minimal bindable command source for CommandManager delegation tests."""

    def __init__(self) -> None:
        self.bound_curriculum: CommandSource | None = None
        self._channels = {"velocity": 3}
        self._current = {"velocity": torch.zeros((2, 3), dtype=torch.float32)}

    def channels(self) -> Mapping[str, int]:
        return self._channels

    def current(self) -> Mapping[str, torch.Tensor]:
        return self._current

    def bind_curriculum(self, source: CommandSource) -> None:
        self.bound_curriculum = source


def test_all_mdp_managers_inherit_from_manager_base() -> None:
    """Every MDP manager shares the common ManagerBase contract."""

    for manager_cls in (
        ActionManager,
        CommandManager,
        CurriculumManager,
        EventManager,
        ObservationManager,
        RewardManager,
        TerminationManager,
    ):
        assert issubclass(manager_cls, ManagerBase)


def test_curriculum_and_command_backward_compatible_reexports() -> None:
    """Legacy import paths under uerl.core.direct stay identity-equivalent."""

    assert direct_curriculum.CurriculumManager is CurriculumManager
    assert direct_curriculum.CurriculumStep is CurriculumStep
    assert direct_curriculum.CurriculumTerm is CurriculumTerm
    assert direct_curriculum.TerrainCurriculum is TerrainCurriculum
    assert direct_task.CommandSource is CommandSource
    assert direct_task.CurriculumBindableCommandSource is CurriculumBindableCommandSource
    assert direct_task.EmptyCommandSource is EmptyCommandSource


def test_command_manager_default_and_delegation() -> None:
    """CommandManager wraps EmptyCommandSource by default and delegates channels/binding."""

    empty = CommandManager()
    assert isinstance(empty.source, EmptyCommandSource)
    assert empty.term_names == ()
    assert dict(empty.channels()) == {}
    assert dict(empty.current()) == {}
    assert empty.bind_curriculum(EmptyCommandSource()) is False
    assert repr(empty) == "CommandManager(terms=[])"

    source = _FakeBindableCommandSource()
    manager = CommandManager(source)
    assert manager.source is source
    assert manager.term_names == ("velocity",)
    assert dict(manager.channels()) == {"velocity": 3}
    assert torch.equal(manager.current()["velocity"], torch.zeros((2, 3), dtype=torch.float32))

    latch = EmptyCommandSource()
    assert manager.bind_curriculum(latch) is True
    assert source.bound_curriculum is latch
    assert repr(manager) == "CommandManager(terms=['velocity'])"


class _NoopCurriculumTerm(CurriculumTerm):
    """Minimal CurriculumTerm for ManagerBase introspection tests."""

    def update(self, step: CurriculumStep) -> dict[str, float]:
        del step
        return {}

    def state_dict(self) -> dict[str, object]:
        return {}

    def load_state_dict(self, state: Mapping[str, object]) -> None:
        del state


def test_curriculum_manager_term_names_and_repr() -> None:
    """CurriculumManager exposes term_names in registration order via ManagerBase."""

    manager = CurriculumManager({"alpha": _NoopCurriculumTerm(), "beta": _NoopCurriculumTerm()})
    assert manager.term_names == ("alpha", "beta")
    assert repr(manager) == "CurriculumManager(terms=['alpha', 'beta'])"
