"""Build launch and Task configuration without importing the learning runtime."""

from __future__ import annotations

from collections.abc import Mapping, Sequence
from pathlib import Path
from typing import TYPE_CHECKING, cast

from ..application.run_config import resolve_run_config
from ..core.config import PresentationMode, ResolvedRunConfig
from ..core.config.snapshot import encode_worker_args

if TYPE_CHECKING:
    from ..core.mdp.managers.curriculum import CurriculumManager
    from ..tasks.registry import TaskRegistry

# Session data and Task math stay on CPU even when the PPO runner uses CUDA.
ENVIRONMENT_DEVICE = "cpu"
TERRAIN_CURRICULUM_TERM = "terrain"
DEFAULT_TRAINING_MAP = "/Game/Maps/NewMap"
# Game DefaultEngine.ini uses deploy substepping. A Worker process must lock
# the Chaos scene to one integration step per engine frame before the scene is created.
WORKER_LOCKSTEP_PHYSICS_ARGS: tuple[str, ...] = (
    "-ini:Engine:[/Script/Engine.PhysicsSettings]:bTickPhysicsAsync=False",
    "-ini:Engine:[/Script/Engine.PhysicsSettings]:bSubstepping=False",
    "-ini:Engine:[/Script/Engine.PhysicsSettings]:bSubsteppingAsync=False",
)
# Subdivide independent Chaos islands into 4x worker groups for multi-core load balancing
# without altering solver iteration counts or physics math.
WORKER_CHAOS_SCHEDULING_ARGS: tuple[str, ...] = (
    "-ini:Engine:[ConsoleVariables]:p.Chaos.Solver.IslandGroups.WorkerMultiplier=4",
)


def _is_standalone_worker_executable(ue_executable: Path) -> bool:
    """Return whether ``ue_executable`` is a cooked standalone binary (no ``.uproject`` / ``-game``)."""

    stem = ue_executable.stem.lower()
    if "editor" in stem:
        return False
    if stem == "uerlhost" or stem.startswith("uerlhost-"):
        return True
    # Also recognize any real staged standalone UE Game package by sibling Engine + Paks layout.
    for root in (ue_executable.parent, ue_executable.parent.parent.parent):
        if (root / "Engine" / "Binaries").is_dir() and any(root.glob("*/Content/Paks")):
            return True
    return False


def build_launch_overrides(
    *,
    ue_executable: Path,
    project: Path,
    map_name: str,
    port: int | None = None,
    presentation: PresentationMode = PresentationMode.NONE,
    window_size: tuple[int, int] = (640, 360),
) -> dict[str, str]:
    """Build generic Session launch values for one UE Worker Run.

    Args:
        ue_executable: Path to ``UnrealEditor-Cmd.exe``.
        project: UE project containing the UERL plugin.
        map_name: UE map argument passed to the Worker.
        port: Bridge port; defaults to 0 so the UE Worker binds an OS ephemeral port.
        presentation: Worker presentation mode. ``NONE`` launches a headless
            Null-RHI Worker; ``VIEWPORT`` installs the UERL observer; ``GAMEPLAY``
            preserves the map's PlayerController and Pawn in a visible window.
        window_size: ``(width, height)`` used only in viewport mode.

    Returns:
        A mapping of Session config paths to their raw override values. The UE
        command line derives entirely from ``session.worker_args``; the UE side
        validates presentation from ``-uerlpresentation=`` and rejects
        ``-nullrhi`` in viewport mode, so the two modes emit disjoint RHI flags.
    """

    if map_name == "/Game/Stylized_Egypt/Maps/Stylized_Egypt_Demo":
        optional_map = project.parent / "Content/Stylized_Egypt/Maps/Stylized_Egypt_Demo.umap"
        present = optional_map.is_file() and optional_map.stat().st_size > 0
        if present:
            with optional_map.open("rb") as stream:
                present = not stream.read(64).startswith(b"version https://git-lfs.github.com/spec/v1")
        if not present:
            raise FileNotFoundError(
                f"Optional Stylized Egypt map is missing or only an LFS pointer: {optional_map}. "
                "Acquire/install your own copy from "
                "https://www.fab.com/listings/c935ca3e-dbb1-4b7d-a080-65de129c60bd "
                "and follow docs/how-to/optional-egypt-demo.md. No replacement map was selected."
            )

    bridge_port = 0 if port is None else port
    target_args = [map_name] if _is_standalone_worker_executable(ue_executable) else [str(project), map_name, "-game"]
    worker_args = [
        *target_args,
        f"-uerlport={bridge_port}",
        f"-uerlpresentation={presentation.value}",
        *_presentation_args(presentation, window_size),
        "-nopause",
        "-nosplash",
        "-stdout",
        "-FullStdOutLogOutput",
        *WORKER_LOCKSTEP_PHYSICS_ARGS,
        *WORKER_CHAOS_SCHEDULING_ARGS,
    ]
    return {
        "session.worker_executable": str(ue_executable),
        "session.worker_args": encode_worker_args(worker_args),
        "session.map_path": map_name,
        "session.port": str(bridge_port),
        "session.presentation_mode": presentation.value,
    }


def _presentation_args(
    presentation: PresentationMode,
    window_size: tuple[int, int],
) -> list[str]:
    """Return the RHI and windowing flags required by one presentation mode."""

    if presentation is PresentationMode.NONE:
        return [
            "-nullrhi",
            "-unattended",
            "-nosound",
            "-notraceserver",
            "-trace=none",
            "-traceautostart=false",
        ]
    width, height = window_size
    if presentation is PresentationMode.GAMEPLAY:
        return [
            "-windowed",
            f"-ResX={width}",
            f"-ResY={height}",
            "-nosound",
        ]
    return [
        "-windowed",
        f"-ResX={width}",
        f"-ResY={height}",
        "-nosound",
        # Viewport training follows the first generic robot instead of using a fixed shot.
        "-uerlfollowrobot=1",
    ]


def build_run_config(
    task_id: str,
    *,
    overrides: Mapping[str, str] | None = None,
) -> ResolvedRunConfig:
    """Resolve one registered Task through the shared Config boundary."""

    return resolve_run_config(task_id, None, overrides or {}).config


def build_run_curriculum(
    registry: TaskRegistry, config: ResolvedRunConfig, *, terrain_level: int | None
) -> CurriculumManager | None:
    """Assemble identical terms for training, evaluation and resume preflight.

    Fixing the Worker terrain level disables its adaptive term, not Task terms.
    """
    from ..core.mdp.lib.curriculum import TerrainLevelTerm
    from ..core.mdp.managers.curriculum import CurriculumManager

    worker = config.worker
    manager = registry.create_curriculum(
        config.task_id, config.task, num_envs=worker.slot_count, device=ENVIRONMENT_DEVICE, run_seed=worker.run_seed
    )
    terrain = worker.terrain_config
    if terrain_level is not None or not terrain:
        return manager

    terms = {} if manager is None else manager.terms
    if TERRAIN_CURRICULUM_TERM in terms:
        raise ValueError("curriculum manager already registers a terrain term")
    term = TerrainLevelTerm(
        num_levels=cast(int, terrain["num_levels"]),
        num_envs=worker.slot_count,
        terrain_size_x=float(cast(Sequence[float], terrain["cell_size"])[0]),
        device=ENVIRONMENT_DEVICE,
        seed=worker.run_seed,
    )
    return CurriculumManager({**terms, TERRAIN_CURRICULUM_TERM: term})
