"""Shared pytest fixtures for the Python test suite."""

from __future__ import annotations

import pytest

from tests.python.builders import build_phantomx_robot_spec
from uerl.core.config import RobotSpec


@pytest.fixture
def phantomx_robot_spec() -> RobotSpec:
    """Provide a fresh merged PhantomX RobotSpec for offline unit tests."""
    return build_phantomx_robot_spec()
