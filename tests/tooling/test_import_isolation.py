from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]

_IMPORT_ISOLATION_CASES: list[tuple[str, str]] = [
    (
        "host_and_native_runner_without_torch",
        """
import importlib.abc
import sys
class RejectTorch(importlib.abc.MetaPathFinder):
    def find_spec(self, fullname, path=None, target=None):
        if fullname == "torch" or fullname.startswith("torch."):
            raise AssertionError("host-only import attempted to load torch")
sys.meta_path.insert(0, RejectTorch())
import kinegen
from kinegen.host import init_host_profile, resolve_host_profile
from scripts.testing.test_runner_support import StageResult, positive_seconds
assert "torch" not in sys.modules
assert positive_seconds("2") == 2.0
assert StageResult("native").status == "not_run"
assert resolve_host_profile is not None
assert init_host_profile is not None
assert kinegen.init is init_host_profile
assert "KineGenDirectEnv" in dir(kinegen)
try:
    kinegen.no_such_public_type
except AttributeError:
    pass
else:
    raise AssertionError("unknown attribute did not fail")
""",
    ),
    (
        "cli_and_codec_session_without_torch_or_socket_coupling",
        """
import ast
import importlib
import importlib.abc
import sys
from pathlib import Path

class RejectTorch(importlib.abc.MetaPathFinder):
    def find_spec(self, fullname, path=None, target=None):
        if fullname == "torch" or fullname.startswith("torch."):
            raise AssertionError("lightweight CLI entrypoint attempted to load torch")

sys.meta_path.insert(0, RejectTorch())
import kinegen.cli.main as cli_main
from kinegen.core.codec.session import SocketBridgeSession

assert cli_main.main(["--help"]) == 0
assert "check" in cli_main._COMMANDS
assert SocketBridgeSession is not None

for path in sorted(Path("src/kinegen/cli").glob("*.py")):
    if path.name != "__init__.py":
        importlib.import_module(f"kinegen.cli.{path.stem}")
assert "torch" not in sys.modules, "importing kinegen.cli.* must not eagerly import torch"
assert "rsl_rl" not in sys.modules, "importing kinegen.cli.* must not eagerly import rsl_rl"

session_src = Path("src/kinegen/core/codec/session.py").read_text(encoding="utf-8")
tree = ast.parse(session_src)
imported_names = set()
for node in ast.walk(tree):
    if isinstance(node, ast.Import):
        imported_names.update(alias.name for alias in node.names)
    elif isinstance(node, ast.ImportFrom):
        if node.module:
            imported_names.add(node.module.split(".")[0])
        imported_names.update(alias.name for alias in node.names)
assert "socket" not in imported_names
assert "SocketTransport" not in imported_names
assert "connect_socket_with_deadline" not in imported_names
""",
    ),
    (
        "public_types_lazy_identity_and_no_circular_submodules",
        """
from kinegen.policy.artifact import RobotRuntime
from kinegen.training.export_contract import ExportContract
from kinegen.core.mdp.plan import ActionPlan, ObservationPlan
assert RobotRuntime is not None and ExportContract is not None
assert ActionPlan is not None and ObservationPlan is not None

import kinegen
from kinegen import KineGenDirectEnv, RobotConfig, KineGenSession, DirectTask, ConfigError
from kinegen.core.direct import KineGenDirectEnv as DirectType, DirectTask as TaskType
from kinegen.core.config import RobotConfig as RobotType
from kinegen.runtime.session import KineGenSession as SessionType
from kinegen.errors import ConfigError as ErrorType
assert KineGenDirectEnv is DirectType
assert RobotConfig is RobotType
assert KineGenSession is SessionType
assert DirectTask is TaskType
assert ConfigError is ErrorType
assert not hasattr(kinegen, "CartPoleTaskConfig")
assert not hasattr(kinegen, "ProcessHandle")
for name in kinegen.__all__:
    value = getattr(kinegen, name)
    assert getattr(kinegen, name) is value
    assert vars(kinegen)[name] is value
""",
    ),
    (
        "check_task_without_algorithm_imports",
        """
import contextlib
import importlib.abc
import io
import json
import sys

class RejectAlgorithm(importlib.abc.MetaPathFinder):
    def find_spec(self, fullname, path=None, target=None):
        if fullname.split(".")[0] in {"rsl_rl", "external_example"}:
            raise AssertionError(f"task preflight imported {fullname}")

sys.meta_path.insert(0, RejectAlgorithm())
from kinegen.cli.main import main

option = "--runner.parameters.algorithm_class_name"
for task, override, objective in (
    ("KineGen-CartPole-Direct", [], "per_step"),
    ("KineGen-PhantomX-Walk", [], "phantomx_physical_time_v1"),
    ("KineGen-CartPole-Direct", [option, "external_example:PPO"], "external_unverified"),
):
    with contextlib.redirect_stdout(io.StringIO()) as out:
        assert main(["check", "task", task, "--json", *override]) == 0
    assert json.loads(out.getvalue())["algorithm"]["objective"] == objective
assert main(["check", "task", "KineGen-PhantomX-Walk", option, "rsl_rl.algorithms.ppo:PPO"]) == 1
assert "kinegen.training.rsl_rl" not in sys.modules
""",
    ),
    (
        "runtime_config_without_policy_learning",
        """
import sys
from pathlib import Path
from kinegen.training import build_launch_overrides, build_run_config
config = build_run_config('KineGen-PhantomX-Walk', overrides={'worker.slot_count': '64'})
assert config.worker.slot_count == 64
launch = build_launch_overrides(
    ue_executable=Path('UE.exe'),
    project=Path('Host.uproject'),
    map_name='/Game/Maps/NewMap',
    port=60001,
)
assert launch['session.port'] == '60001'
assert launch['session.map_path'] == '/Game/Maps/NewMap'
assert 'rsl_rl' not in sys.modules
assert 'tensorboard' not in sys.modules
from kinegen.training import run_training, run_evaluation
from kinegen.training import runner
assert run_training is runner.run_training
assert run_evaluation is runner.run_evaluation
assert 'rsl_rl' in sys.modules
""",
    ),
]


@pytest.mark.parametrize(
    ("case_id", "source"),
    _IMPORT_ISOLATION_CASES,
    ids=[case[0] for case in _IMPORT_ISOLATION_CASES],
)
def test_import_isolation(case_id: str, source: str) -> None:
    del case_id
    env = {**os.environ, "PYTHONPATH": os.pathsep.join((str(REPO / "src"), str(REPO)))}
    result = subprocess.run(
        [sys.executable, "-c", source],
        cwd=REPO,
        env=env,
        capture_output=True,
        text=True,
        timeout=90,
    )
    assert result.returncode == 0, result.stdout + result.stderr
