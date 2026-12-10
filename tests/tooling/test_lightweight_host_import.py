"""Host-only entry points must not allocate a training runtime in the parent."""

from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]


def _probe(source: str) -> None:
    env = {**os.environ, "PYTHONPATH": os.pathsep.join((str(REPO / "src"), str(REPO)))}
    result = subprocess.run(
        [sys.executable, "-c", source],
        cwd=REPO,
        env=env,
        capture_output=True,
        text=True,
        timeout=60,
    )
    assert result.returncode == 0, result.stdout + result.stderr


def test_host_and_native_runner_import_without_torch() -> None:
    _probe("""
import importlib.abc
import sys
class RejectTorch(importlib.abc.MetaPathFinder):
    def find_spec(self, fullname, path=None, target=None):
        if fullname == "torch" or fullname.startswith("torch."):
            raise AssertionError("host-only import attempted to load torch")
sys.meta_path.insert(0, RejectTorch())
import uerl
from uerl.host import resolve_host_profile
from scripts.test_runner_support import StageResult, positive_seconds
assert "torch" not in sys.modules
assert positive_seconds("2") == 2.0
assert StageResult("native").status == "not_run"
assert resolve_host_profile is not None
assert "UERLDirectEnv" in dir(uerl)
try:
    uerl.no_such_public_type
except AttributeError:
    pass
else:
    raise AssertionError("unknown attribute did not fail")
""")


def test_public_types_retain_identity_and_cache_after_lazy_resolution() -> None:
    _probe("""
import uerl
from uerl import UERLDirectEnv, RobotConfig, UERLSession, DirectTask, ConfigError
from uerl.core.direct import UERLDirectEnv as DirectType, DirectTask as TaskType
from uerl.core.config import RobotConfig as RobotType
from uerl.runtime.session import UERLSession as SessionType
from uerl.errors import ConfigError as ErrorType
assert UERLDirectEnv is DirectType
assert RobotConfig is RobotType
assert UERLSession is SessionType
assert DirectTask is TaskType
assert ConfigError is ErrorType
assert not hasattr(uerl, "CartPoleTaskConfig")
assert not hasattr(uerl, "ProcessHandle")
for name in uerl.__all__:
    value = getattr(uerl, name)
    assert getattr(uerl, name) is value
    assert vars(uerl)[name] is value
""")


def test_cli_main_and_codec_session_import_without_torch_or_socket_coupling() -> None:
    _probe("""
import ast
import importlib.abc
import sys
from pathlib import Path

class RejectTorch(importlib.abc.MetaPathFinder):
    def find_spec(self, fullname, path=None, target=None):
        if fullname == "torch" or fullname.startswith("torch."):
            raise AssertionError("lightweight CLI entrypoint attempted to load torch")

sys.meta_path.insert(0, RejectTorch())
import uerl.cli.main as cli_main
from uerl.core.codec.session import SocketBridgeSession

assert "torch" not in sys.modules
assert cli_main.main(["--help"]) == 0
assert "check" in cli_main._COMMANDS
assert SocketBridgeSession is not None

session_src = Path("src/uerl/core/codec/session.py").read_text(encoding="utf-8")
tree = ast.parse(session_src)
imported_names = set()
for node in ast.walk(tree):
    if isinstance(node, ast.Import):
        imported_names.update(alias.name for alias in node.names)
    elif isinstance(node, ast.ImportFrom):
        imported_names.update(alias.name for alias in node.names)
assert "socket" not in imported_names
assert "SocketTransport" not in imported_names
assert "connect_socket_with_deadline" not in imported_names
""")


def test_all_cli_modules_import_without_torch() -> None:
    _probe("""
import importlib
import sys
from pathlib import Path

for path in sorted(Path("src/uerl/cli").glob("*.py")):
    if path.name == "__init__.py":
        continue
    importlib.import_module(f"uerl.cli.{path.stem}")

assert "torch" not in sys.modules, "importing uerl.cli.* must not eagerly import torch"
assert "rsl_rl" not in sys.modules, "importing uerl.cli.* must not eagerly import rsl_rl"
""")
