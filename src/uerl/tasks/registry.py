"""Define typed Task factories, explicit registration, and stable lookup."""

import os
from collections.abc import Callable, Sequence
from dataclasses import dataclass
from importlib import metadata
from typing import Protocol, TypeAlias

from ..core.config.models import (
    DirectTaskConfig,
    LoggingConfig,
    RslRlRunnerConfig,
    SessionConfig,
    WorkerConfig,
)
from ..core.config.robot import RobotSpec
from ..core.direct.curriculum import CurriculumManager
from ..core.direct.task import DirectTask
from ..core.mdp.managers.event import EventManager
from ..errors import RegistryError
from .evaluation import TaskEvaluator

__all__ = [
    "CurriculumFactory",
    "EvaluationFactory",
    "EvaluationFormatter",
    "RunnerConfigFactory",
    "create_default_registry",
    "TaskConfigFactory",
    "TaskFactory",
    "TaskRegistration",
    "TaskRegistry",
    "WorkerConfigFactory",
]


class TaskFactory(Protocol):
    """Build a Task and optionally bind its reflected RobotSpec."""

    def __call__(self, config: DirectTaskConfig, *, robot_spec: RobotSpec | None = None) -> DirectTask: ...


WorkerConfigFactory: TypeAlias = Callable[[], WorkerConfig]
TaskConfigFactory: TypeAlias = Callable[[], DirectTaskConfig]
RunnerConfigFactory: TypeAlias = Callable[[], RslRlRunnerConfig]
CurriculumFactory: TypeAlias = Callable[[DirectTaskConfig, int, str, int], CurriculumManager]
EventManagerFactory: TypeAlias = Callable[..., EventManager]
EvaluationFactory: TypeAlias = Callable[[float], TaskEvaluator]
EvaluationFormatter: TypeAlias = Callable[[object], str]


@dataclass(frozen=True, slots=True)
class TaskRegistration:
    """Register a stable Task ID with per-Run Task and Config factories.

    Attributes:
        task_id: Non-empty stable lookup key.
        task_version: Version used to detect conflicting registrations.
        environment_id: Authoritative UE Environment identifier for this Task.
        robot_id: Authoritative UE Robot identifier for this Task.
        task_factory: Callable that builds a fresh DirectTask for one Config.
        worker_config_factory: Callable that builds one fresh UE projection.
        task_config_factory: Callable that builds one fresh DirectTask Config.
        runner_config_factory: Callable that builds one fresh Python runner Config.
        session_config: Default process, endpoint, and protocol settings.
        logging_config: Default Run evidence settings.
    """

    task_id: str
    task_version: str
    environment_id: str
    robot_id: str
    task_factory: TaskFactory
    worker_config_factory: WorkerConfigFactory
    task_config_factory: TaskConfigFactory
    runner_config_factory: RunnerConfigFactory
    session_config: SessionConfig
    logging_config: LoggingConfig
    curriculum_factory: CurriculumFactory | None = None
    evaluation_factory: EvaluationFactory | None = None
    evaluation_formatter: EvaluationFormatter | None = None
    event_manager_factory: EventManagerFactory | None = None


class TaskRegistry:
    """Store explicitly registered Tasks without runtime module discovery.

    Registration is keyed by stable Task ID. A second registration is rejected
    even when the caller supplies a different configuration, so lookup remains
    deterministic for one process.
    """

    def __init__(self) -> None:
        """Create an empty explicit registry."""

        self._registrations: dict[str, TaskRegistration] = {}

    def register(self, registration: TaskRegistration) -> None:
        """Register one Task ID or raise a deterministic conflict error.

        Args:
            registration: Complete immutable Task metadata and per-Run factories.

        Raises:
            RegistryError: If the Task ID is empty, already exists at the same
                version, conflicts with an existing version, or contains a
                non-callable factory.

        Side effects:
            Add the registration to this registry only after all conflict checks
            pass. Failed registration leaves the registry unchanged.
        """

        if not isinstance(registration, TaskRegistration):
            raise RegistryError("factory must return TaskRegistration", code="INVALID_REGISTRATION")
        if not isinstance(registration.task_id, str) or not registration.task_id.strip():
            raise RegistryError("Task ID must not be empty", code="EMPTY_TASK_ID")
        for factory_name, factory in (
            ("task_factory", registration.task_factory),
            ("worker_config_factory", registration.worker_config_factory),
            ("task_config_factory", registration.task_config_factory),
            ("runner_config_factory", registration.runner_config_factory),
        ):
            if not callable(factory):
                raise RegistryError(
                    f"{factory_name} must be callable",
                    code="INVALID_FACTORY",
                    task_id=registration.task_id,
                )
        if registration.curriculum_factory is not None and not callable(registration.curriculum_factory):
            raise RegistryError(
                "curriculum_factory must be callable",
                code="INVALID_FACTORY",
                task_id=registration.task_id,
            )
        if registration.event_manager_factory is not None and not callable(registration.event_manager_factory):
            raise RegistryError(
                "event_manager_factory must be callable",
                code="INVALID_FACTORY",
                task_id=registration.task_id,
            )
        for formatter_name, formatter in (
            ("evaluation_factory", registration.evaluation_factory),
            ("evaluation_formatter", registration.evaluation_formatter),
        ):
            if formatter is not None and not callable(formatter):
                raise RegistryError(
                    f"{formatter_name} must be callable",
                    code="INVALID_FACTORY",
                    task_id=registration.task_id,
                )
        existing = self._registrations.get(registration.task_id)
        if existing is not None:
            code = (
                "DUPLICATE_TASK_ID" if existing.task_version == registration.task_version else "TASK_VERSION_CONFLICT"
            )
            raise RegistryError(
                "Task ID is already registered",
                code=code,
                task_id=registration.task_id,
            )
        self._registrations[registration.task_id] = registration

    def resolve(self, task_id: str) -> TaskRegistration:
        """Return the unique registration for a Task ID.

        Args:
            task_id: Stable ID previously accepted by ``register``.

        Returns:
            The exact registered metadata object; the registry does not clone
            or mutate it.

        Raises:
            RegistryError: If no registration exists for ``task_id``.
        """

        try:
            return self._registrations[task_id]
        except KeyError as exc:
            raise RegistryError("Unknown Task ID", code="UNKNOWN_TASK_ID", task_id=task_id) from exc

    def create_task_config(self, task_id: str) -> DirectTaskConfig:
        """Create a fresh DirectTask Config from one registered Task.

        Args:
            task_id: Stable ID previously accepted by ``register``.

        Returns:
            A newly created typed Config owned by the caller's Run. The
            registration retains only the factory and never receives this value
            back for mutation.

        Raises:
            RegistryError: If no registration exists for ``task_id``.
        """

        return self.resolve(task_id).task_config_factory()

    def create_worker_config(self, task_id: str) -> WorkerConfig:
        """Create a fresh typed UE projection from one registered Task.

        Args:
            task_id: Stable ID previously accepted by ``register``.

        Returns:
            A newly created Worker Config for one Run.

        Raises:
            RegistryError: If no registration exists for ``task_id``.
        """

        return self.resolve(task_id).worker_config_factory()

    def create_runner_config(self, task_id: str) -> RslRlRunnerConfig:
        """Create a fresh Python runner Config from one registered Task.

        Args:
            task_id: Stable ID previously accepted by ``register``.

        Returns:
            A newly created runner Config retained by the Python Run only.

        Raises:
            RegistryError: If no registration exists for ``task_id``.
        """

        return self.resolve(task_id).runner_config_factory()

    def create_task(
        self,
        task_id: str,
        config: DirectTaskConfig | None = None,
        *,
        robot_spec: RobotSpec | None = None,
    ) -> DirectTask:
        """Create a fresh DirectTask from a registered Task and optional Config.

        Args:
            task_id: Stable ID previously accepted by ``register``.
            config: Typed DirectTask Config to pass to the factory. When omitted,
                the registry creates one fresh Config first.

        Returns:
            A new Task instance with no shared mutable registration state.

        Raises:
            RegistryError: If no registration exists for ``task_id``.
        """

        registration = self.resolve(task_id)
        task_config = config if config is not None else registration.task_config_factory()
        if robot_spec is None:
            return registration.task_factory(task_config)
        return registration.task_factory(task_config, robot_spec=robot_spec)

    def create_curriculum(
        self,
        task_id: str,
        config: DirectTaskConfig,
        *,
        num_envs: int,
        device: str,
        run_seed: int,
    ) -> CurriculumManager | None:
        """Create a task's optional curriculum manager for one Run."""

        factory = self.resolve(task_id).curriculum_factory
        if factory is None:
            return None
        return factory(config, num_envs, device, run_seed)

    def create_evaluator(self, task_id: str, *, sample_hz: float) -> TaskEvaluator | None:
        """Create the optional Task-owned evaluator for one rollout."""

        factory = self.resolve(task_id).evaluation_factory
        return None if factory is None else factory(sample_hz)

    def format_evaluation(self, task_id: str, result: object) -> str | None:
        """Format one result through its Task-owned formatter, if provided."""

        formatter = self.resolve(task_id).evaluation_formatter
        return None if formatter is None else formatter(result)

    def list(self) -> tuple[TaskRegistration, ...]:
        """Return registrations in stable Task ID and version order.

        Returns:
            A new tuple sorted by ``(task_id, task_version)``. Mutating the
            returned tuple is impossible and does not affect the registry.
        """

        return tuple(sorted(self._registrations.values(), key=lambda item: (item.task_id, item.task_version)))


def register_external_tasks(registry: TaskRegistry, names: Sequence[str]) -> None:
    """Load one zero-argument TaskRegistration factory per entry-point name."""

    if not names:
        return
    points = metadata.entry_points(group="uerl.tasks")
    for name in names:
        matches = [point for point in points if point.name == name]
        if not matches:
            raise RegistryError(
                f"External Task entry point {name!r} not found in group 'uerl.tasks'; "
                "install its package or correct UERL_TASK_PLUGINS",
                code="EXTERNAL_TASK_NOT_FOUND",
            )
        if len(matches) != 1:
            raise RegistryError(
                f"External Task entry point {name!r} is declared by multiple installed packages; "
                "use unique entry-point names",
                code="DUPLICATE_ENTRY_POINT",
            )
        point = matches[0]
        try:
            factory = point.load()
            if not callable(factory):
                raise RegistryError("entry point must be a callable factory", code="INVALID_FACTORY")
            registration = factory()
            registry.register(registration)
        except RegistryError as exc:
            raise RegistryError(
                f"External Task {name!r} ({point.value}), Task ID {exc.task_id!r}: {exc}",
                code=exc.code,
                task_id=exc.task_id,
            ) from exc
        except Exception as exc:
            raise RegistryError(
                f"External Task {name!r} ({point.value}) failed to load: {exc}; "
                "check the installed package and its zero-argument registration factory",
                code="EXTERNAL_TASK_LOAD_FAILED",
            ) from exc


def create_default_registry(*, external_tasks: Sequence[str] | None = None) -> TaskRegistry:
    """Combine built-ins with enabled ``uerl.tasks`` entry-point factories.

    ``None`` reads comma-separated entry-point names from UERL_TASK_PLUGINS;
    an explicit sequence (including an empty one) overrides the environment.
    Enabled factories execute trusted Python code in this process.
    """

    from .cartpole.registration import register_cartpole
    from .phantomx.registration import register_phantomx

    registry = TaskRegistry()
    register_cartpole(registry)
    register_phantomx(registry)
    names = external_tasks
    if names is None:
        names = tuple(name.strip() for name in os.environ.get("UERL_TASK_PLUGINS", "").split(",") if name.strip())
    register_external_tasks(registry, names)
    return registry
