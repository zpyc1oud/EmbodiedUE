"""Enforce that direct ``rsl_rl`` imports stay confined to ``src/uerl/training/rsl_rl/``."""

from __future__ import annotations

import ast
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
ALLOWED_PREFIX = "src/uerl/training/rsl_rl/"


def _direct_rsl_rl_imports(path: Path) -> list[tuple[int, str]]:
    tree = ast.parse(path.read_text(encoding="utf-8-sig"), filename=str(path))
    hits: list[tuple[int, str]] = []
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                if alias.name == "rsl_rl" or alias.name.startswith("rsl_rl."):
                    hits.append((node.lineno, alias.name))
        elif isinstance(node, ast.ImportFrom) and node.level == 0:
            module = node.module or ""
            if module == "rsl_rl" or module.startswith("rsl_rl."):
                hits.append((node.lineno, module))
    return hits


def test_no_direct_rsl_rl_imports_outside_adapter_package() -> None:
    leaks: list[str] = []
    for py_file in sorted((REPO_ROOT / "src/uerl").rglob("*.py")):
        rel = py_file.relative_to(REPO_ROOT).as_posix()
        if rel.startswith(ALLOWED_PREFIX):
            continue
        for line_no, imported in _direct_rsl_rl_imports(py_file):
            leaks.append(f"{rel}:{line_no} imports {imported}")
    assert not leaks, "Direct rsl_rl imports leaked outside src/uerl/training/rsl_rl/:\n" + "\n".join(leaks)
