from __future__ import annotations

from typing import Any


class KineGenError(Exception):
    pass


class ConfigError(KineGenError):
    def __init__(self, message: str, *, code: str = "CONFIG_ERROR", path: str | None = None) -> None:
        super().__init__(message)
        self.code = code
        self.path = path


class RegistryError(KineGenError):
    def __init__(self, message: str, *, code: str = "REGISTRY_ERROR", task_id: str | None = None) -> None:
        super().__init__(message)
        self.code = code
        self.task_id = task_id


class ProtocolError(KineGenError):
    pass


class BridgeProtocolError(ProtocolError):
    def __init__(
        self,
        message: str,
        *,
        code: str = "PROTOCOL_ERROR",
        phase: str = "codec",
        details: dict[str, Any] | None = None,
    ) -> None:
        super().__init__(message)
        self.code = code
        self.phase = phase
        self.details = details or {}


class SessionError(KineGenError):
    pass
