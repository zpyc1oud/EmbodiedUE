"""Shared type-annotation and dataclass coercion primitives for config boundaries."""

from __future__ import annotations

import types
from operator import attrgetter
from typing import Any, Union, get_args, get_origin


def read_dataclass_field(instance: Any, name: str) -> Any:
    """Read a declared field from a dataclass instance without ``getattr``."""

    return attrgetter(name)(instance)


def is_union_origin(origin: Any) -> bool:
    """Return True when ``origin`` represents a ``Union`` or ``X | Y`` type."""

    return origin is Union or origin is types.UnionType


def is_strict_int(value: Any) -> bool:
    """Return True only for exact ``int`` instances (excluding ``bool``)."""

    return type(value) is int


def is_strict_number(value: Any) -> bool:
    """Return True for ``int`` or ``float`` values while excluding ``bool``."""

    return not isinstance(value, bool) and isinstance(value, (int, float))


def unwrap_optional(annotation: Any) -> tuple[Any, bool]:
    """Return ``(inner_type, allows_none)`` for ``T | None`` and union annotations."""

    origin = get_origin(annotation)
    if is_union_origin(origin):
        args = list(get_args(annotation))
        none_type = type(None)
        allows_none = any(arg is none_type for arg in args)
        non_none = [arg for arg in args if arg is not none_type]
        if allows_none and len(non_none) == 1:
            return non_none[0], True
        if allows_none and not non_none:
            return none_type, True
        if len(non_none) > 1:
            # Preserve multi-alternative unions such as ``str | tuple[str, ...]``.
            combined: Any = non_none[0]
            for alternative in non_none[1:]:
                combined = combined | alternative
            return combined, allows_none
    return annotation, False


def tuple_element_types(annotation: Any, length: int) -> tuple[Any, ...] | None:
    """Return per-position element annotations for ``tuple[...]``, or None on length mismatch."""

    args = get_args(annotation)
    if len(args) == 2 and args[1] is Ellipsis:
        return (args[0],) * length
    if len(args) == length:
        return args
    return None
