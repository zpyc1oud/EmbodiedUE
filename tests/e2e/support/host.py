from __future__ import annotations

import os
import tempfile
from pathlib import Path

from uerl.host import HostProfile, resolve_host_profile


def resolve_test_host(
    *,
    config_path: Path | None = None,
    ue_root: Path | None = None,
    ue_executable: Path | None = None,
    project: Path | None = None,
) -> HostProfile:
    return resolve_host_profile(
        config_path=config_path,
        ue_root=ue_root,
        ue_executable=ue_executable,
        project=project,
    )


def host_environment(profile: HostProfile, output_directory: Path) -> dict[str, str]:
    del profile
    return {
        **os.environ,
        "UERL_TEST_OUTPUT_DIR": str(output_directory),
    }


def worker_log_path(name: str) -> str:
    directory = Path(os.environ.get("UERL_TEST_OUTPUT_DIR", tempfile.gettempdir()))
    directory.mkdir(parents=True, exist_ok=True)
    descriptor, path = tempfile.mkstemp(prefix=name + "-", suffix=".log", dir=directory)
    os.close(descriptor)
    return path
