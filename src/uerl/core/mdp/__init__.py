"""MDP plan data models and lazy-loaded Python plan execution."""

from __future__ import annotations

from importlib import import_module
from typing import TYPE_CHECKING, Any

from .plan import (
    PLAN_VERSION,
    ActionPlan,
    ObservationPlan,
    ParamValue,
    PlanOp,
)

if TYPE_CHECKING:
    from .executor import ActionPlanExecutor, PlanExecutor, PlanInputs
    from .operators import OperatorSpec, register_operator, registered_operators, require_operator

_LAZY_EXPORTS: dict[str, str] = {
    "ActionPlanExecutor": ".executor",
    "PlanExecutor": ".executor",
    "PlanInputs": ".executor",
    "OperatorSpec": ".operators",
    "register_operator": ".operators",
    "registered_operators": ".operators",
    "require_operator": ".operators",
}


def __getattr__(name: str) -> Any:
    module_name = _LAZY_EXPORTS.get(name)
    if module_name is None:
        raise AttributeError(f"module {__name__!r} has no attribute {name!r}")
    value = getattr(import_module(module_name, __name__), name)
    globals()[name] = value
    return value


__all__ = [
    "PLAN_VERSION",
    "ActionPlan",
    "ActionPlanExecutor",
    "ObservationPlan",
    "OperatorSpec",
    "ParamValue",
    "PlanExecutor",
    "PlanInputs",
    "PlanOp",
    "register_operator",
    "registered_operators",
    "require_operator",
]
