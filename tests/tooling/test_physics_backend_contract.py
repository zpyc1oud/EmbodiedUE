"""Contract supervision tests for IUERLPhysicsBackend and its Chaos implementation.

Mechanically verifies that every pure-virtual method declared on
``IUERLPhysicsBackend`` is:
1. Overridden in ``UERLChaosPhysicsBackend.cpp``;
2. Implemented with a real, non-stub body (no TODO/FIXME/checkNoEntry/unimplemented);
3. Invoked by at least one production callsite outside ``Private/Chaos/`` and ``Private/Tests/``;
4. Covered by at least one assertion/call in ``UERLPhysicsBackendTests.cpp``.
"""

from __future__ import annotations

import re
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
BACKEND_HEADER = REPO_ROOT / "engine/Plugins/UERLEngine/Source/UERLRobot/Public/UERLPhysicsBackend.h"
CHAOS_BACKEND_CPP = REPO_ROOT / "engine/Plugins/UERLEngine/Source/UERLRobot/Private/Chaos/UERLChaosPhysicsBackend.cpp"
BACKEND_TESTS_CPP = (
    REPO_ROOT / "engine/Plugins/UERLEngine/Source/UERLRobot/Private/Tests/Unit/UERLPhysicsBackendTests.cpp"
)
PROD_SOURCE_ROOTS = (
    REPO_ROOT / "engine/Plugins/UERLEngine/Source",
    REPO_ROOT / "engine/Plugins/UERLTraining/Source",
)

_PURE_VIRTUAL_RE = re.compile(
    r"virtual\s+[\w:<>\s*&]+?\b(\w+)\s*\([^;{]*?\)\s*(?:const\s*)?=\s*0\s*;",
    re.DOTALL,
)
_STUB_MARKERS_RE = re.compile(r"\b(?:TODO|FIXME|checkNoEntry|unimplemented)\b", re.IGNORECASE)


def _extract_pure_virtual_methods(header_text: str) -> list[str]:
    class_start = header_text.index("class UERLROBOT_API IUERLPhysicsBackend")
    class_end = header_text.index("};", class_start)
    class_body = header_text[class_start:class_end]
    return _PURE_VIRTUAL_RE.findall(class_body)


def _extract_override_body(cpp_text: str, method_name: str) -> str | None:
    pattern = re.compile(rf"\b{re.escape(method_name)}\s*\([^;{{]*?\)\s*(?:const\s*)?override\s*\{{", re.DOTALL)
    match = pattern.search(cpp_text)
    if not match:
        return None
    depth = 1
    idx = match.end()
    while idx < len(cpp_text) and depth > 0:
        ch = cpp_text[idx]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
        idx += 1
    return cpp_text[match.end() : idx - 1].strip()


def _production_cpp_sources() -> list[Path]:
    files: list[Path] = []
    for root in PROD_SOURCE_ROOTS:
        for path in sorted(root.rglob("*")):
            if not path.is_file() or path.suffix.lower() not in {".h", ".cpp"}:
                continue
            rel = path.relative_to(REPO_ROOT).as_posix()
            if "/Private/Tests/" in rel or "/Private/Chaos/" in rel or path == BACKEND_HEADER:
                continue
            files.append(path)
    return files


def test_every_backend_method_is_implemented_non_stub_wired_and_tested() -> None:
    methods = _extract_pure_virtual_methods(BACKEND_HEADER.read_text(encoding="utf-8-sig"))
    assert len(methods) >= 12, f"Expected full IUERLPhysicsBackend contract, found only: {methods}"

    chaos_cpp = CHAOS_BACKEND_CPP.read_text(encoding="utf-8-sig")
    tests_cpp = BACKEND_TESTS_CPP.read_text(encoding="utf-8-sig")
    prod_corpus = "\n".join(p.read_text(encoding="utf-8-sig") for p in _production_cpp_sources())

    for method in methods:
        body = _extract_override_body(chaos_cpp, method)
        assert body is not None, f"IUERLPhysicsBackend::{method} is missing an override in UERLChaosPhysicsBackend.cpp"
        assert body, f"IUERLPhysicsBackend::{method} has an empty body in UERLChaosPhysicsBackend.cpp"
        assert not _STUB_MARKERS_RE.search(body), f"IUERLPhysicsBackend::{method} contains stub marker: {body}"
        assert body not in {"return false;", "return true;"}, (
            f"IUERLPhysicsBackend::{method} is a trivial stub return: {body}"
        )

        call_re = re.compile(rf"(?:->|\.)\s*{re.escape(method)}\s*\(")
        assert call_re.search(prod_corpus), (
            f"IUERLPhysicsBackend::{method} has no production callsite outside Private/Chaos/ and Private/Tests/"
        )
        assert call_re.search(tests_cpp), (
            f"IUERLPhysicsBackend::{method} is not exercised in UERLPhysicsBackendTests.cpp"
        )
