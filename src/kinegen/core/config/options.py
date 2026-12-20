"""Pure-Python CLI/config option helpers with zero PyTorch dependency."""

from __future__ import annotations

import re
from collections.abc import Sequence

RESOLVED_CONFIG_FILENAME = "resolved_config.yaml"
_CONFIG_PATH = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*(\.[A-Za-z_][A-Za-z0-9_]*)+$")


def parse_config_options(entries: Sequence[str]) -> dict[str, str]:
    options: dict[str, str] = {}
    index = 0
    while index < len(entries):
        token = entries[index]
        if not token.startswith("--") or token == "--":
            raise ValueError(f"expected --<dotted-path> <value>, got {token!r}")
        path = token[2:]
        if "=" in path or not _CONFIG_PATH.fullmatch(path):
            raise ValueError(f"expected --<dotted-path> <value>, got {token!r}")
        if path in options:
            raise ValueError(f"duplicate configuration path: {path}")
        if index + 1 >= len(entries) or entries[index + 1].startswith("--"):
            raise ValueError(f"missing value for configuration path: {path}")
        options[path] = entries[index + 1]
        index += 2
    return options


__all__ = ["RESOLVED_CONFIG_FILENAME", "parse_config_options"]
