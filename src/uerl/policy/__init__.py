"""Policy artifact and deployment types (independent of training)."""

from .artifact import (
    ARTIFACT_FORMAT_VERSION,
    POLICY_METADATA_KEY,
    ArtifactMetadata,
    ArtifactTiming,
    PolicyArtifact,
    RobotRuntime,
    RobotRuntimeActuator,
)

__all__ = [
    "ARTIFACT_FORMAT_VERSION",
    "POLICY_METADATA_KEY",
    "ArtifactMetadata",
    "ArtifactTiming",
    "PolicyArtifact",
    "ReferencePolicyRunner",
    "RobotRuntime",
    "RobotRuntimeActuator",
]


def __getattr__(name: str) -> object:
    if name == "ReferencePolicyRunner":
        from .reference import ReferencePolicyRunner

        return ReferencePolicyRunner
    raise AttributeError(f"module {__name__!r} has no attribute {name!r}")
