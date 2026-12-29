#!/usr/bin/env python3
"""Verify C++ <-> Swift protocol sync, YAML validity, and balanced braces across iPadLink."""

from __future__ import annotations

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
CPP_HEADER = ROOT / "shared" / "include" / "ipadlink" / "protocol.hpp"
SWIFT_PROTO = ROOT / "ipad" / "Shared" / "Protocol.swift"
CI_YAML = ROOT / ".github" / "workflows" / "build.yml"
XCODEGEN_YAML = ROOT / "ipad" / "project.yml"


def extract_cpp_constants(text: str) -> dict[str, int]:
    out: dict[str, int] = {}
    for m in re.finditer(r"k(ProtocolMagic|ProtocolVersion|PortWinToIpad|PortIpadToWin)\s*=\s*(0x[0-9A-Fa-f]+|\d+)", text):
        out[m.group(1)] = int(m.group(2), 0)
    return out


def extract_swift_constants(text: str) -> dict[str, int]:
    mapping = {
        "protocolMagic": "ProtocolMagic",
        "protocolVersion": "ProtocolVersion",
        "portWinToIpad": "PortWinToIpad",
        "portIpadToWin": "PortIpadToWin",
    }
    out: dict[str, int] = {}
    for m in re.finditer(r"static let (protocolMagic|protocolVersion|portWinToIpad|portIpadToWin)\s*:\s*\w+\s*=\s*(0x[0-9A-Fa-f]+|\d+)", text):
        out[mapping[m.group(1)]] = int(m.group(2), 0)
    return out


def extract_enum_block(text: str, pattern: str) -> str:
    m = re.search(pattern, text, re.S)
    if not m:
        raise ValueError(f"Could not find block matching: {pattern}")
    return m.group(1)


def extract_cpp_enum(block: str) -> dict[str, int]:
    out: dict[str, int] = {}
    for m in re.finditer(r"^\s*([A-Za-z][A-Za-z0-9]*)\s*=\s*(0x[0-9A-Fa-f]+|\d+)", block, re.M):
        out[m.group(1).lower()] = int(m.group(2), 0)
    return out


def extract_swift_enum(block: str) -> dict[str, int]:
    out: dict[str, int] = {}
    for m in re.finditer(r"^\s*case\s+([A-Za-z][A-Za-z0-9]*)\s*=\s*(0x[0-9A-Fa-f]+|\d+)", block, re.M):
        out[m.group(1).lower()] = int(m.group(2), 0)
    return out


def extract_swift_optionset(block: str) -> dict[str, int]:
    out: dict[str, int] = {}
    for m in re.finditer(r"static let ([A-Za-z][A-Za-z0-9]*)\s*=\s*\w+\(rawValue:\s*(0x[0-9A-Fa-f]+|\d+)\)", block):
        out[m.group(1).lower()] = int(m.group(2), 0)
    return out


def strip_comments_and_strings(src: str) -> str:
    # Handles // line comments, /* */ block comments, R"(...)" raw strings, and "..." / '...' strings.
    result: list[str] = []
    i = 0
    n = len(src)
    while i < n:
        ch = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            end = src.find("\n", i)
            i = n if end == -1 else end + 1
        elif ch == "/" and nxt == "*":
            end = src.find("*/", i + 2)
            i = n if end == -1 else end + 2
        elif ch == "R" and src[i:i + 3] == 'R"(':
            end = src.find(')"', i + 3)
            i = n if end == -1 else end + 2
        elif ch == '"':
            i += 1
            while i < n:
                if src[i] == "\\":
                    i += 2
                elif src[i] == '"':
                    i += 1
                    break
                else:
                    i += 1
        elif ch == "'":
            i += 1
            while i < n:
                if src[i] == "\\":
                    i += 2
                elif src[i] == "'":
                    i += 1
                    break
                else:
                    i += 1
        else:
            result.append(ch)
            i += 1
    return "".join(result)


def check_balanced_braces(path: pathlib.Path) -> list[str]:
    text = strip_comments_and_strings(path.read_text(encoding="utf-8"))
    stack: list[tuple[str, int]] = []
    pairs = {"}": "{", ")": "(", "]": "["}
    line = 1
    for ch in text:
        if ch == "\n":
            line += 1
        elif ch in "{([":
            stack.append((ch, line))
        elif ch in "})]":
            if not stack or stack[-1][0] != pairs[ch]:
                return [f"{path.relative_to(ROOT)}: unmatched '{ch}' at ~line {line}"]
            stack.pop()
    if stack:
        ch, ln = stack[-1]
        return [f"{path.relative_to(ROOT)}: unclosed '{ch}' opened at ~line {ln}"]
    return []


def check_yaml(path: pathlib.Path) -> list[str]:
    if not path.exists():
        return [f"Missing YAML file: {path.relative_to(ROOT)}"]
    try:
        import yaml  # type: ignore
    except ImportError:
        # Minimal fallback check if PyYAML is absent.
        raw = path.read_text(encoding="utf-8")
        if "\t" in raw:
            return [f"{path.relative_to(ROOT)}: contains tab indentation"]
        return []
    try:
        yaml.safe_load(path.read_text(encoding="utf-8"))
    except Exception as exc:
        return [f"{path.relative_to(ROOT)}: YAML parse error: {exc}"]
    return []


def main() -> int:
    errors: list[str] = []

    cpp_text = CPP_HEADER.read_text(encoding="utf-8")
    swift_text = SWIFT_PROTO.read_text(encoding="utf-8")

    # 1. Constants check.
    cpp_consts = extract_cpp_constants(cpp_text)
    swift_consts = extract_swift_constants(swift_text)
    if cpp_consts != swift_consts:
        errors.append(f"Protocol constants mismatch:\n  C++:   {cpp_consts}\n  Swift: {swift_consts}")

    # 2. PacketType enum check.
    cpp_pt = extract_cpp_enum(extract_enum_block(cpp_text, r"enum class PacketType\s*:\s*uint16_t\s*\{(.*?)\};"))
    swift_pt = extract_swift_enum(extract_enum_block(swift_text, r"enum PacketType\s*:\s*UInt16\s*\{(.*?)\}"))
    if cpp_pt != swift_pt:
        errors.append(f"PacketType mismatch:\n  C++:   {cpp_pt}\n  Swift: {swift_pt}")

    # 3. PacketFlags bitmask check.
    cpp_pf_raw = extract_cpp_enum(extract_enum_block(cpp_text, r"enum PacketFlags\s*:\s*uint16_t\s*\{(.*?)\};"))
    cpp_pf = {k.removeprefix("flag"): v for k, v in cpp_pf_raw.items() if k != "flagnone"}
    swift_pf = extract_swift_optionset(extract_enum_block(swift_text, r"struct PacketFlags\s*:\s*OptionSet\s*\{(.*?)\}"))
    if cpp_pf != swift_pf:
        errors.append(f"PacketFlags mismatch:\n  C++:   {cpp_pf}\n  Swift: {swift_pf}")

    # 4. Small enum checks.
    enum_pairs = [
        ("EndpointRole", "uint8_t", "UInt8"),
        ("VideoCodec", "uint8_t", "UInt8"),
        ("QualityPreset", "uint8_t", "UInt8"),
        ("InputMode", "uint8_t", "UInt8"),
        ("SqueezeAction", "uint8_t", "UInt8"),
        ("OrientationLock", "uint8_t", "UInt8"),
        ("PenPhase", "uint8_t", "UInt8"),
        ("TouchGesture", "uint8_t", "UInt8"),
        ("PencilActionType", "uint8_t", "UInt8"),
    ]
    for name, ctype, stype in enum_pairs:
        cb = extract_cpp_enum(extract_enum_block(cpp_text, rf"enum class {name}\s*:\s*{ctype}\s*\{{(.*?)\}};"))
        sb = extract_swift_enum(extract_enum_block(swift_text, rf"enum {name}\s*:\s*{stype}\s*\{{(.*?)\}}"))
        if cb != sb:
            errors.append(f"{name} mismatch:\n  C++:   {cb}\n  Swift: {sb}")

    # 5. PenFlags bitmask check.
    cpp_penf_raw = extract_cpp_enum(extract_enum_block(cpp_text, r"enum PenFlags\s*:\s*uint8_t\s*\{(.*?)\};"))
    cpp_penf = {k.removeprefix("penflag"): v for k, v in cpp_penf_raw.items() if k != "penflagnone"}
    swift_penf = extract_swift_optionset(extract_enum_block(swift_text, r"struct PenFlags\s*:\s*OptionSet\s*\{(.*?)\}"))
    if cpp_penf != swift_penf:
        errors.append(f"PenFlags mismatch:\n  C++:   {cpp_penf}\n  Swift: {swift_penf}")

    # 6. Check YAML files.
    errors.extend(check_yaml(CI_YAML))
    errors.extend(check_yaml(XCODEGEN_YAML))

    # 7. Check balanced braces on all C++, Swift, and Metal source files.
    checked_files = 0
    for ext in ("*.hpp", "*.cpp", "*.swift", "*.metal"):
        for path in sorted(ROOT.rglob(ext)):
            if any(part.startswith("build-") for part in path.parts):
                continue
            errors.extend(check_balanced_braces(path))
            checked_files += 1

    if errors:
        for e in errors:
            print(f"ERROR: {e}", file=sys.stderr)
        return 1

    print(f"ALL CHECKS PASSED (constants={len(cpp_consts)}, packetTypes={len(cpp_pt)}, filesChecked={checked_files})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
