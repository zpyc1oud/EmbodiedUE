from __future__ import annotations

import os
import tempfile
from pathlib import Path

from kinegen.host import HostProfile, resolve_host_profile

_UE_ROOT_ENV = "KINEGEN_TEST_UE_ROOT"
_UE_EXECUTABLE_ENV = "KINEGEN_TEST_UE_EXECUTABLE"
_PROJECT_ENV = "KINEGEN_TEST_PROJECT"


def resolve_test_host(
    *,
    config_path: Path | None = None,
    ue_root: Path | None = None,
    ue_executable: Path | None = None,
    project: Path | None = None,
) -> HostProfile:
    if config_path is None and ue_root is None and ue_executable is None and project is None:
        inherited_root = os.environ.get(_UE_ROOT_ENV)
        inherited_executable = os.environ.get(_UE_EXECUTABLE_ENV)
        inherited_project = os.environ.get(_PROJECT_ENV)
        if inherited_root and inherited_executable and inherited_project:
            ue_root = Path(inherited_root)
            ue_executable = Path(inherited_executable)
            project = Path(inherited_project)

    return resolve_host_profile(
        config_path=config_path,
        ue_root=ue_root,
        ue_executable=ue_executable,
        project=project,
    )


def host_environment(profile: HostProfile, output_directory: Path) -> dict[str, str]:
    return {
        **os.environ,
        _UE_ROOT_ENV: str(profile.ue_root),
        _UE_EXECUTABLE_ENV: str(profile.ue_executable),
        _PROJECT_ENV: str(profile.project),
        "KINEGEN_TEST_OUTPUT_DIR": str(output_directory),
    }


def worker_log_path(name: str) -> str:
    directory = Path(os.environ.get("KINEGEN_TEST_OUTPUT_DIR", tempfile.gettempdir()))
    directory.mkdir(parents=True, exist_ok=True)
    descriptor, path = tempfile.mkstemp(prefix=name + "-", suffix=".log", dir=directory)
    os.close(descriptor)
    return path
