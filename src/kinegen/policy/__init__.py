from .artifact import (
    POLICY_METADATA_KEY,
    ArtifactMetadata,
    ArtifactTiming,
    PolicyArtifact,
    RobotRuntime,
    RobotRuntimeActuator,
)
from .e2e_graph import FrameSlot, OutputColumn, build_e2e_artifact

__all__ = [
    "POLICY_METADATA_KEY",
    "ArtifactMetadata",
    "ArtifactTiming",
    "FrameSlot",
    "OutputColumn",
    "PolicyArtifact",
    "ReferencePolicyRunner",
    "RobotRuntime",
    "RobotRuntimeActuator",
    "build_e2e_artifact",
]


def __getattr__(name: str) -> object:
    if name == "ReferencePolicyRunner":
        from .reference import ReferencePolicyRunner

        return ReferencePolicyRunner
    raise AttributeError(f"module {__name__!r} has no attribute {name!r}")
