"""Shared pytest fixtures for E2E tests."""

from __future__ import annotations

from collections.abc import Iterator

import pytest

from tests.e2e.support.shared_host import SharedWorkerPool


@pytest.fixture(scope="session")
def shared_ue_host(tmp_path_factory: pytest.TempPathFactory) -> Iterator[SharedWorkerPool]:
    """Provide a per-pytest-process pool of persistent headless UE hosts."""
    pool = SharedWorkerPool(tmp_path_factory.mktemp("shared-ue-host"))
    try:
        yield pool
    finally:
        pool.close_all()
