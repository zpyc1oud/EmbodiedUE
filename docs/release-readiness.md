# Release readiness

Original EmbodiedUE code, documentation, and configuration are licensed under **Apache-2.0** ([LICENSE](../LICENSE)), and the project is currently **Early-Stage** (`0.1.0` development line).

## Pre-release checklist

| Item | Current state | Required before `v0.1.0` tag |
|---|---|---|
| Clean-host Windows/UE 5.8 build | Verified locally on Windows/UE 5.8 | Confirm Editor build, UE Automation, and standalone Win64 packaging from a clean checkout |
| Plugin package (`UERLEngine`) | Built via `scripts/package_plugin.py` (`RunUAT BuildPlugin`) | Verify self-contained plugin ZIP drops into an external UE 5.8 project with zero Python runtime dependency |
| Training & export pipeline | Live Chaos training + offline `.uerlpol` export | Record passing smoke run -> export -> in-game PIE/packaged verification |
| Version alignment | `pyproject.toml`, `.uplugin`, `CHANGELOG.md` on `0.1.0` | Keep versions aligned when tagging a release |

UE 5.8 is a separately acquired prerequisite under Epic's applicable agreements. See [Third-party notices](../THIRD_PARTY_NOTICES.md) for Python dependency licenses.
