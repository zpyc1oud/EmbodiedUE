"""Declare frozen configuration specs with strict mapping construction."""

from __future__ import annotations

import math
import operator
from collections.abc import Callable, Mapping
from dataclasses import MISSING as DC_MISSING
from dataclasses import (
    dataclass,
    field,
    fields,
    is_dataclass,
)
from dataclasses import replace as dc_replace
from enum import Enum
from typing import Any, Literal, TypeVar, cast, dataclass_transform, get_args, get_origin, get_type_hints

from uerl.errors import ConfigError

from ._coercion import (
    is_strict_int,
    is_strict_number,
    is_union_origin,
    read_dataclass_field,
    tuple_element_types,
    unwrap_optional,
)

T = TypeVar("T")

_CONSTRAINTS_KEY = "configspec_constraints"
_CONFIGSPEC_HINTS: dict[type[Any], dict[str, Any]] = {}


class _Missing:
    """Sentinel for required fields that must be supplied by the payload."""

    def __repr__(self) -> str:
        return "MISSING"

    def __bool__(self) -> bool:
        return False


MISSING: Any = _Missing()


@dataclass(frozen=True, slots=True)
class _FieldConstraints:
    """Numeric, structural, and parsing constraints attached via ``spec_field`` metadata."""

    gt: float | None = None
    ge: float | None = None
    lt: float | None = None
    le: float | None = None
    finite: bool = False
    integral: bool = False
    min_length: int | None = None
    item_gt: float | None = None
    ordered: bool = False
    require_all: bool = False


def spec_field(
    *,
    default: Any = DC_MISSING,
    default_factory: Any = DC_MISSING,
    gt: float | None = None,
    ge: float | None = None,
    lt: float | None = None,
    le: float | None = None,
    finite: bool = False,
    integral: bool = False,
    min_length: int | None = None,
    item_gt: float | None = None,
    ordered: bool = False,
    require_all: bool = False,
) -> Any:
    """Declare a config field with optional numeric or parsing constraint metadata.

    Args:
        default: Field default, or ``MISSING`` when the field is required.
        default_factory: Optional zero-arg factory used instead of ``default``.
        gt: Exclusive lower bound.
        ge: Inclusive lower bound.
        lt: Exclusive upper bound.
        le: Inclusive upper bound.
        finite: When true, reject NaN and infinities.
        integral: When true, require a non-bool ``int``.
        min_length: Minimum length for ``str`` or sequence values.
        item_gt: Exclusive lower bound applied to each sequence element.
        ordered: When true, require a two-number sequence with lower <= upper.
        require_all: When true, nested ``@configspec`` mappings parsed for this
            field must supply every public field explicitly even when defaults exist.

    Returns:
        A ``dataclasses.field`` carrying constraint metadata.
    """

    constraints = _FieldConstraints(
        gt=gt,
        ge=ge,
        lt=lt,
        le=le,
        finite=finite,
        integral=integral,
        min_length=min_length,
        item_gt=item_gt,
        ordered=ordered,
        require_all=require_all,
    )
    metadata = {_CONSTRAINTS_KEY: constraints}
    if default_factory is not DC_MISSING and default_factory is not MISSING:
        return field(default_factory=default_factory, metadata=metadata)
    if default is DC_MISSING:
        return field(default=MISSING, metadata=metadata)
    return field(default=default, metadata=metadata)


@dataclass_transform(frozen_default=True, field_specifiers=(spec_field, field))
def configspec(cls: type[T]) -> type[T]:
    """Turn a class into a frozen slots dataclass with mapping helpers.

    Differences from a plain dataclass:
      - ``MISSING`` fields omitted from a payload raise ``ConfigError``
      - ``from_mapping`` rejects unknown keys and records dotted ``path``
      - nested ``@configspec`` fields recurse automatically
      - ``to_dict`` yields a JSON-like tree consumable by ``canonical``
    """

    decorated = dataclass(frozen=True, slots=True)(cls)

    def _from_mapping(
        cls_: type[T],
        payload: Mapping[str, Any],
        *,
        path: str = "",
        require_all: bool = False,
    ) -> T:
        return from_mapping(cls_, payload, path=path, require_all=require_all)

    def _to_dict(self: T) -> dict[str, Any]:
        return to_dict(self)

    def _replace(self: T, **overrides: Any) -> T:
        return replace(self, **overrides)

    _CONFIGSPEC_HINTS[decorated] = get_type_hints(decorated)
    target: Any = decorated
    target.from_mapping = classmethod(_from_mapping)
    target.to_dict = _to_dict
    target.replace = _replace
    return decorated


def _spec_fields(obj: Any) -> tuple[Any, ...]:
    return fields(obj)


def _replace_spec_instance(instance: Any, coerced: dict[str, Any]) -> Any:
    return dc_replace(instance, **coerced)


def from_mapping(
    spec: type[T],
    payload: Mapping[str, Any],
    *,
    path: str = "",
    require_all: bool = False,
) -> T:
    """Strictly construct a ``@configspec`` instance from a mapping.

    Args:
        spec: Decorated configuration class.
        payload: User-provided mapping (typically YAML-loaded).
        path: Dotted path prefix for nested error reporting.
        require_all: When true, require every public field in ``spec`` (and its
            nested ``@configspec`` fields) to be present in ``payload``, even if
            the dataclass declares defaults.

    Returns:
        A fully validated frozen configuration instance.

    Raises:
        ConfigError: When the payload is not a mapping, contains unknown keys,
            omits required fields, or fails type/constraint checks.
    """

    if not _is_configspec_type(spec):
        raise TypeError(f"{spec!r} is not a @configspec class")
    mapping = _require_mapping(payload, path)
    spec_fields = _spec_fields(spec)
    field_by_name = {item.name: item for item in spec_fields}
    for key in mapping:
        if key not in field_by_name or key.startswith("_"):
            raise ConfigError(
                f"unknown configuration key {key!r}",
                code="CONFIG_UNKNOWN_KEY",
                path=_join_path(path, key),
            )

    hints = _type_hints_of(spec)
    values: dict[str, Any] = {}
    for item in spec_fields:
        field_path = _join_path(path, item.name)
        annotation = hints.get(item.name, item.type)
        if item.name.startswith("_"):
            if item.default is not DC_MISSING:
                values[item.name] = item.default
            elif item.default_factory is not DC_MISSING:
                values[item.name] = item.default_factory()
            else:
                values[item.name] = ()
            continue
        if item.name in mapping:
            values[item.name] = _parse_field_value(
                item,
                annotation,
                mapping[item.name],
                field_path,
                require_all=require_all,
            )
            continue
        if require_all:
            raise ConfigError(
                f"missing required configuration field {item.name!r}",
                code="CONFIG_MISSING_FIELD",
                path=field_path,
            )
        if item.default is not DC_MISSING:
            if item.default is MISSING:
                raise ConfigError(
                    f"missing required configuration field {item.name!r}",
                    code="CONFIG_MISSING_FIELD",
                    path=field_path,
                )
            values[item.name] = item.default
            continue
        if item.default_factory is not DC_MISSING:
            values[item.name] = item.default_factory()
            continue
        raise ConfigError(
            f"missing required configuration field {item.name!r}",
            code="CONFIG_MISSING_FIELD",
            path=field_path,
        )

    return spec(**values)


def to_dict(instance: Any) -> dict[str, Any]:
    """Export a ``@configspec`` instance as a JSON-like mapping.

    Nested configspecs become dicts and tuples become lists so the result is
    consumable by ``uerl.core.config.canonical``. Derived fields whose names
    start with ``_`` are omitted so ``from_mapping`` can round-trip the payload.
    """

    if not _is_configspec_instance(instance):
        raise TypeError(f"{type(instance)!r} is not a @configspec instance")
    return {
        item.name: _to_jsonable_value(read_dataclass_field(instance, item.name))
        for item in _spec_fields(instance)
        if not item.name.startswith("_")
    }


def replace(instance: T, **overrides: Any) -> T:
    """Return a new instance with selected fields replaced.

    The original instance is left unchanged. Unknown override names raise
    ``ConfigError(code=CONFIG_UNKNOWN_KEY)``. Override values are validated
    with the same rules as ``from_mapping``.
    """

    if not _is_configspec_instance(instance):
        raise TypeError(f"{type(instance)!r} is not a @configspec instance")
    field_by_name = {item.name: item for item in _spec_fields(instance)}
    hints = _type_hints_of(type(instance))
    coerced: dict[str, Any] = {}
    for key, value in overrides.items():
        if key not in field_by_name or key.startswith("_"):
            raise ConfigError(
                f"unknown configuration key {key!r}",
                code="CONFIG_UNKNOWN_KEY",
                path=key,
            )
        annotation = hints.get(key, field_by_name[key].type)
        coerced[key] = _parse_field_value(field_by_name[key], annotation, value, key)
    return cast(T, _replace_spec_instance(instance, coerced))


def _type_hints_of(spec: type[Any]) -> dict[str, Any]:
    cached = _CONFIGSPEC_HINTS.get(spec)
    if cached is not None:
        return cached
    hints = get_type_hints(spec)
    _CONFIGSPEC_HINTS[spec] = hints
    return hints


def _is_configspec_type(spec: Any) -> bool:
    return isinstance(spec, type) and is_dataclass(spec) and any(base in _CONFIGSPEC_HINTS for base in spec.__mro__)


def _is_configspec_instance(value: Any) -> bool:
    return _is_configspec_type(type(value))


def _join_path(path: str, key: str) -> str:
    return f"{path}.{key}" if path else key


def _require_mapping(value: Any, path: str) -> Mapping[str, Any]:
    if not isinstance(value, Mapping) or any(not isinstance(key, str) for key in value):
        raise ConfigError(
            "expected a mapping with string keys",
            code="CONFIG_NOT_MAPPING",
            path=path or None,
        )
    return value


def _constraints_of(item: Any) -> _FieldConstraints:
    raw = item.metadata.get(_CONSTRAINTS_KEY)
    if isinstance(raw, _FieldConstraints):
        return raw
    return _FieldConstraints()


def _parse_field_value(
    item: Any,
    annotation: Any,
    value: Any,
    path: str,
    *,
    require_all: bool = False,
) -> Any:
    if value is MISSING:
        raise ConfigError(
            f"missing required configuration field {item.name!r}",
            code="CONFIG_MISSING_FIELD",
            path=path,
        )
    constraints = _constraints_of(item)
    parsed = _coerce_value(
        annotation,
        value,
        path,
        require_all=require_all or constraints.require_all,
    )
    _apply_constraints(parsed, constraints, path)
    return parsed


def _coerce_literal(inner: Any, value: Any, path: str) -> Any:
    allowed = get_args(inner)
    if value not in allowed:
        raise ConfigError(
            f"expected one of {allowed!r}, got {value!r}",
            code="CONFIG_OUT_OF_RANGE",
            path=path,
        )
    return value


def _coerce_union(inner: Any, value: Any, path: str, *, require_all: bool) -> Any:
    alternatives = [arg for arg in get_args(inner) if arg is not type(None)]
    errors: list[ConfigError] = []
    for alternative in alternatives:
        try:
            return _coerce_value(alternative, value, path, require_all=require_all)
        except ConfigError as exc:
            errors.append(exc)
    if errors:
        raise errors[0]
    raise ConfigError(
        f"expected one of {alternatives!r}, got {type(value).__name__}",
        code="CONFIG_TYPE_MISMATCH",
        path=path,
    )


def _coerce_enum(inner: type[Enum], value: Any, path: str) -> Enum:
    if isinstance(value, inner):
        return value
    try:
        return inner(value)
    except ValueError as exc:
        allowed_values = tuple(member.value for member in inner)
        raise ConfigError(
            f"expected one of {allowed_values!r}, got {value!r}",
            code="CONFIG_OUT_OF_RANGE",
            path=path,
        ) from exc


def _coerce_bool(value: Any, path: str) -> bool:
    if type(value) is not bool:
        raise ConfigError(
            f"expected bool, got {type(value).__name__}",
            code="CONFIG_TYPE_MISMATCH",
            path=path,
        )
    return value


def _coerce_str(value: Any, path: str) -> str:
    if not isinstance(value, str):
        raise ConfigError(
            f"expected str, got {type(value).__name__}",
            code="CONFIG_TYPE_MISMATCH",
            path=path,
        )
    return value


def _coerce_float(value: Any, path: str) -> float:
    if not is_strict_number(value):
        raise ConfigError(
            f"expected float, got {type(value).__name__}",
            code="CONFIG_TYPE_MISMATCH",
            path=path,
        )
    return float(value)


def _coerce_int(value: Any, path: str) -> int:
    if not is_strict_int(value):
        raise ConfigError(
            f"expected int, got {type(value).__name__}",
            code="CONFIG_TYPE_MISMATCH",
            path=path,
        )
    return cast(int, value)


_PRIMITIVE_COERCERS: dict[type[Any], Callable[[Any, str], Any]] = {
    float: _coerce_float,
    int: _coerce_int,
    bool: _coerce_bool,
    str: _coerce_str,
}


def _coerce_value(
    annotation: Any,
    value: Any,
    path: str,
    *,
    require_all: bool = False,
) -> Any:
    if annotation is Any:
        return value

    inner, allows_none = unwrap_optional(annotation)
    origin = get_origin(inner)
    if origin is Literal:
        return _coerce_literal(inner, value, path)

    if value is None:
        if allows_none:
            return None
        raise ConfigError(
            f"expected {annotation!r}, got None",
            code="CONFIG_TYPE_MISMATCH",
            path=path,
        )

    if is_union_origin(origin):
        return _coerce_union(inner, value, path, require_all=require_all)

    if _is_configspec_type(inner):
        if isinstance(value, inner):
            return value
        return from_mapping(inner, _require_mapping(value, path), path=path, require_all=require_all)

    if isinstance(inner, type) and issubclass(inner, Enum):
        return _coerce_enum(inner, value, path)

    if origin is tuple:
        return _coerce_tuple(inner, value, path, require_all=require_all)

    if origin is dict or inner is dict:
        return _coerce_string_key_mapping(value, path)

    coercer = _PRIMITIVE_COERCERS.get(inner)
    if coercer is not None:
        return coercer(value, path)

    if isinstance(inner, type) and not isinstance(value, inner):
        raise ConfigError(
            f"expected {inner.__name__}, got {type(value).__name__}",
            code="CONFIG_TYPE_MISMATCH",
            path=path,
        )
    return value


def _coerce_tuple(
    annotation: Any,
    value: Any,
    path: str,
    *,
    require_all: bool = False,
) -> tuple[Any, ...]:
    if not isinstance(value, (list, tuple)):
        raise ConfigError(
            f"expected tuple, got {type(value).__name__}",
            code="CONFIG_TYPE_MISMATCH",
            path=path,
        )
    element_types = tuple_element_types(annotation, len(value))
    if element_types is None:
        expected_len = len(get_args(annotation))
        raise ConfigError(
            f"expected tuple of length {expected_len}, got length {len(value)}",
            code="CONFIG_TYPE_MISMATCH",
            path=path,
        )
    return tuple(
        _coerce_value(elem_type, item, f"{path}[{index}]", require_all=require_all)
        for index, (elem_type, item) in enumerate(zip(element_types, value, strict=True))
    )


def _coerce_string_key_mapping(value: Any, path: str) -> dict[str, Any]:
    if not isinstance(value, Mapping) or any(not isinstance(key, str) for key in value):
        raise ConfigError(
            "expected a mapping with string keys",
            code="CONFIG_TYPE_MISMATCH",
            path=path,
        )
    return dict(value)


def _check_min_length(value: Any, min_length: int, path: str) -> None:
    if not isinstance(value, (str, tuple, list)):
        raise ConfigError(
            f"expected a sized value, got {type(value).__name__}",
            code="CONFIG_TYPE_MISMATCH",
            path=path,
        )
    if len(value) < min_length:
        raise ConfigError(
            f"expected length >= {min_length}",
            code="CONFIG_OUT_OF_RANGE",
            path=path,
        )


def _check_item_gt(value: Any, item_gt: float, path: str) -> None:
    if not isinstance(value, (tuple, list)):
        raise ConfigError(
            f"expected a sequence, got {type(value).__name__}",
            code="CONFIG_TYPE_MISMATCH",
            path=path,
        )
    for index, item in enumerate(value):
        if not is_strict_number(item):
            raise ConfigError(
                f"expected a number, got {type(item).__name__}",
                code="CONFIG_TYPE_MISMATCH",
                path=f"{path}[{index}]",
            )
        if not float(item) > item_gt:
            raise ConfigError(
                f"expected value > {item_gt}",
                code="CONFIG_OUT_OF_RANGE",
                path=f"{path}[{index}]",
            )


def _check_ordered_pair(value: Any, path: str) -> None:
    if not isinstance(value, (tuple, list)) or len(value) != 2:
        raise ConfigError(
            "expected an ordered pair",
            code="CONFIG_TYPE_MISMATCH",
            path=path,
        )
    lower, upper = value
    for index, item in enumerate((lower, upper)):
        if not is_strict_number(item):
            raise ConfigError(
                f"expected a number, got {type(item).__name__}",
                code="CONFIG_TYPE_MISMATCH",
                path=f"{path}[{index}]",
            )
        if not math.isfinite(float(item)):
            raise ConfigError(
                "expected a finite number",
                code="CONFIG_NOT_FINITE",
                path=f"{path}[{index}]",
            )
    if float(lower) > float(upper):
        raise ConfigError(
            "expected lower bound <= upper bound",
            code="CONFIG_OUT_OF_RANGE",
            path=path,
        )


def _check_numeric_bounds(value: Any, constraints: _FieldConstraints, path: str) -> None:
    bounds = (
        (constraints.gt, operator.gt, ">"),
        (constraints.ge, operator.ge, ">="),
        (constraints.lt, operator.lt, "<"),
        (constraints.le, operator.le, "<="),
    )
    if not constraints.finite and all(bound is None for bound, _, _ in bounds):
        return

    if not is_strict_number(value):
        raise ConfigError(
            f"expected a number, got {type(value).__name__}",
            code="CONFIG_TYPE_MISMATCH",
            path=path,
        )
    numeric = float(value)
    if constraints.finite and not math.isfinite(numeric):
        raise ConfigError(
            "expected a finite number",
            code="CONFIG_NOT_FINITE",
            path=path,
        )
    for bound, comparator, symbol in bounds:
        if bound is not None and not comparator(numeric, bound):
            raise ConfigError(
                f"expected value {symbol} {bound}",
                code="CONFIG_OUT_OF_RANGE",
                path=path,
            )


def _apply_constraints(value: Any, constraints: _FieldConstraints, path: str) -> None:
    if constraints.min_length is not None:
        _check_min_length(value, constraints.min_length, path)
    if constraints.item_gt is not None:
        _check_item_gt(value, constraints.item_gt, path)
    if constraints.ordered:
        _check_ordered_pair(value, path)
    if constraints.integral and not is_strict_int(value):
        raise ConfigError(
            f"expected an integral int, got {type(value).__name__}",
            code="CONFIG_TYPE_MISMATCH",
            path=path,
        )
    _check_numeric_bounds(value, constraints, path)


def _to_jsonable_value(value: Any) -> Any:
    if _is_configspec_instance(value):
        return to_dict(value)
    if isinstance(value, Enum):
        return value.value
    if isinstance(value, tuple):
        return [_to_jsonable_value(item) for item in value]
    return value


__all__ = [
    "MISSING",
    "configspec",
    "from_mapping",
    "replace",
    "spec_field",
    "to_dict",
]
