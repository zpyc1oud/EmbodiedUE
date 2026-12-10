"""Generate read-only Python and C++ wire protocol constants from protocol/bridge_protocol.json."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_SCHEMA_PATH = REPO_ROOT / "protocol" / "bridge_protocol.json"
PY_OUTPUT_REL = Path("src/uerl/core/codec/_protocol_generated.py")
CPP_OUTPUT_REL = Path("engine/Plugins/UERLTraining/Source/UERLTransport/Public/UERLProtocolGenerated.h")


def _parse_hex_or_int(raw: str | int, *, field: str) -> int:
    if isinstance(raw, bool):
        raise ValueError(f"{field} must be an int or hex string, got bool")
    if isinstance(raw, int):
        return raw
    if isinstance(raw, str) and raw.startswith("0x"):
        return int(raw, 16)
    raise ValueError(f"{field} must be an int or 0x-prefixed hex string, got {raw!r}")


def load_protocol_schema(schema_path: Path) -> dict[str, Any]:
    """Load and validate the declarative bridge protocol schema."""

    data: dict[str, Any] = json.loads(schema_path.read_text(encoding="utf-8"))
    if data.get("schema_version") != 1:
        raise ValueError(f"Unsupported protocol schema_version: {data.get('schema_version')!r}")
    for section in ("wire", "messages", "flags", "bridge_error_codes"):
        if section not in data:
            raise ValueError(f"Protocol schema missing required section: {section!r}")
    return data


def render_python(schema: dict[str, Any]) -> str:
    """Render the read-only Python constants module."""

    wire = schema["wire"]
    magic = _parse_hex_or_int(wire["magic"], field="wire.magic")
    major = _parse_hex_or_int(wire["protocol_major"], field="wire.protocol_major")
    minor = _parse_hex_or_int(wire["protocol_minor"], field="wire.protocol_minor")
    header_size = _parse_hex_or_int(wire["frame_header_size"], field="wire.frame_header_size")
    max_control = _parse_hex_or_int(wire["max_control_payload_bytes"], field="wire.max_control_payload_bytes")
    max_data = _parse_hex_or_int(wire["max_data_payload_bytes"], field="wire.max_data_payload_bytes")

    messages = schema["messages"]
    flags = schema["flags"]
    error_codes = schema["bridge_error_codes"]

    lines: list[str] = [
        '"""Generated U4 SocketBridge wire constants. DO NOT EDIT — regenerate via scripts/generate_protocol.py."""',
        "",
        "from __future__ import annotations",
        "",
        "from enum import IntEnum",
        "",
        f"MAGIC = 0x{magic:08X}",
        f"PROTOCOL = ({major}, {minor})",
        f"HEADER_SIZE = {header_size}",
        f"MAX_CONTROL_PAYLOAD_BYTES = {max_control}",
        f"MAX_DATA_PAYLOAD_BYTES = {max_data}",
        "",
    ]

    for msg in messages:
        code = _parse_hex_or_int(msg["code"], field=f"messages.{msg['py_name']}.code")
        lines.append(f"{msg['py_name']} = 0x{code:04X}")

    lines.append("")
    for flag in flags:
        mask = _parse_hex_or_int(flag["mask"], field=f"flags.{flag['py_name']}.mask")
        lines.append(f"{flag['py_name']} = 0x{mask:04X}")

    known_flags_expr = " | ".join(flag["py_name"] for flag in flags)
    control_names = ", ".join(msg["py_name"] for msg in messages if msg["control"])
    known_names = ", ".join(msg["py_name"] for msg in messages)
    lines.extend(
        [
            f"KNOWN_FLAGS = {known_flags_expr}",
            f"CONTROL_MESSAGES = frozenset({{{control_names}}})",
            f"KNOWN_MESSAGES = frozenset({{{known_names}}})",
            "",
            "",
            "class BridgeErrorCode(IntEnum):",
            '    """Stable Worker error categories shared across the Bridge boundary."""',
            "",
        ]
    )
    for err in error_codes:
        code = _parse_hex_or_int(err["code"], field=f"bridge_error_codes.{err['py_name']}.code")
        lines.append(f"    {err['py_name']} = {code}")

    all_exports = [
        "BridgeErrorCode",
        "CONTROL_MESSAGES",
        "HEADER_SIZE",
        "KNOWN_FLAGS",
        "KNOWN_MESSAGES",
        "MAGIC",
        "MAX_CONTROL_PAYLOAD_BYTES",
        "MAX_DATA_PAYLOAD_BYTES",
        "PROTOCOL",
        *(msg["py_name"] for msg in messages),
        *(flag["py_name"] for flag in flags),
    ]
    lines.extend(["", "", "__all__ = ["])
    for name in sorted(all_exports):
        lines.append(f'    "{name}",')
    lines.extend(["]", ""])
    return "\n".join(lines)


def render_cpp(schema: dict[str, Any]) -> str:
    """Render the read-only C++ header included by UERLProtocol.h and UERLBridgeTypes.h."""

    wire = schema["wire"]
    magic = _parse_hex_or_int(wire["magic"], field="wire.magic")
    major = _parse_hex_or_int(wire["protocol_major"], field="wire.protocol_major")
    minor = _parse_hex_or_int(wire["protocol_minor"], field="wire.protocol_minor")
    header_size = _parse_hex_or_int(wire["frame_header_size"], field="wire.frame_header_size")
    max_control = _parse_hex_or_int(wire["max_control_payload_bytes"], field="wire.max_control_payload_bytes")
    max_data = _parse_hex_or_int(wire["max_data_payload_bytes"], field="wire.max_data_payload_bytes")

    messages = schema["messages"]
    flags = schema["flags"]
    error_codes = schema["bridge_error_codes"]

    lines: list[str] = [
        "#pragma once",
        "",
        "// Generated from protocol/bridge_protocol.json. DO NOT EDIT.",
        "// Regenerate with: uv run python scripts/generate_protocol.py",
        "",
        '#include "CoreMinimal.h"',
        "",
        "namespace UERLProtocol",
        "{",
        "\t/** Define protocol constants and payload limits for the SocketBridge frame boundary. */",
        f"\tconstexpr uint32 Magic = 0x{magic:08X};",
        f"\tconstexpr uint16 Major = {major};",
        f"\tconstexpr uint16 Minor = {minor};",
        f"\tconstexpr int32 FrameHeaderSize = {header_size};",
        f"\tconstexpr uint32 MaxControlPayloadBytes = {max_control};",
        f"\tconstexpr uint32 MaxDataPayloadBytes = {max_data};",
        "",
        "\t/** Identify the payload semantics carried by a frame. */",
        "\tenum class EMessage : uint16",
        "\t{",
    ]
    for msg in messages:
        code = _parse_hex_or_int(msg["code"], field=f"messages.{msg['cpp_name']}.code")
        lines.append(f"\t\t{msg['cpp_name']} = 0x{code:04X},")
    lines.extend(
        [
            "\t};",
            "",
            "\t/** Identify the direction and transaction flags carried by a frame. */",
            "\tenum EFlags : uint16",
            "\t{",
        ]
    )
    for flag in flags:
        mask = _parse_hex_or_int(flag["mask"], field=f"flags.{flag['cpp_name']}.mask")
        lines.append(f"\t\t{flag['cpp_name']} = 0x{mask:04X},")
    known_flags_expr = " | ".join(flag["cpp_name"] for flag in flags)
    lines.extend(
        [
            "\t};",
            "",
            f"\tconstexpr uint16 KnownFlags = {known_flags_expr};",
            "",
            "\t/** Return whether a message opcode is defined by the protocol schema. */",
            "\tconstexpr bool IsKnownMessage(EMessage Message)",
            "\t{",
            "\t\tswitch (Message)",
            "\t\t{",
        ]
    )
    for msg in messages:
        lines.append(f"\t\tcase EMessage::{msg['cpp_name']}:")
    lines.extend(
        [
            "\t\t\treturn true;",
            "\t\tdefault:",
            "\t\t\treturn false;",
            "\t\t}",
            "\t}",
            "",
            "\t/** Return whether a message uses the control-plane payload limit. */",
            "\tconstexpr bool IsControlMessage(EMessage Message)",
            "\t{",
            "\t\tswitch (Message)",
            "\t\t{",
        ]
    )
    for msg in messages:
        if msg["control"]:
            lines.append(f"\t\tcase EMessage::{msg['cpp_name']}:")
    lines.extend(
        [
            "\t\t\treturn true;",
            "\t\tdefault:",
            "\t\t\treturn false;",
            "\t\t}",
            "\t}",
            "}",
            "",
            "/** Define stable Worker error categories returned through the Bridge seam. */",
            "namespace UERLBridgeError",
            "{",
        ]
    )
    for err in error_codes:
        code = _parse_hex_or_int(err["code"], field=f"bridge_error_codes.{err['cpp_name']}.code")
        lines.append(f"\tconstexpr int32 {err['cpp_name']} = {code};")
    lines.extend(["}", ""])
    return "\n".join(lines)


def generate_outputs(repo_root: Path, schema_path: Path) -> dict[Path, str]:
    """Render all generated protocol artifacts keyed by absolute output path."""

    schema = load_protocol_schema(schema_path)
    return {
        repo_root / PY_OUTPUT_REL: render_python(schema),
        repo_root / CPP_OUTPUT_REL: render_cpp(schema),
    }


def run_codegen(repo_root: Path, schema_path: Path, *, check: bool) -> list[Path]:
    """Write or verify generated protocol files; return list of stale paths in check mode."""

    rendered = generate_outputs(repo_root, schema_path)
    stale: list[Path] = []
    for path, expected in rendered.items():
        current = path.read_text(encoding="utf-8") if path.is_file() else None
        if current != expected:
            if check:
                stale.append(path)
            else:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(expected, encoding="utf-8", newline="\n")
    return stale


def main(argv: list[str] | None = None) -> int:
    """CLI entrypoint for protocol codegen and CI drift verification."""

    parser = argparse.ArgumentParser(description="Generate or verify Python/C++ SocketBridge protocol constants.")
    parser.add_argument("--schema", type=Path, default=DEFAULT_SCHEMA_PATH)
    parser.add_argument("--check", action="store_true", help="Exit non-zero if generated files are out of date.")
    args = parser.parse_args(argv)

    stale = run_codegen(REPO_ROOT, args.schema, check=args.check)
    if args.check:
        if stale:
            for path in stale:
                rel = path.relative_to(REPO_ROOT).as_posix()
                print(f"[ERROR] Protocol artifact out of date: {rel}", file=sys.stderr)
            print("Run `uv run python scripts/generate_protocol.py` to regenerate.", file=sys.stderr)
            return 1
        print("[PASS] Protocol generated artifacts match protocol/bridge_protocol.json.")
        return 0
    print("[OK] Regenerated Python and C++ protocol artifacts from protocol/bridge_protocol.json.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
