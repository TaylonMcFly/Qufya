"""Read the same typed INI as native ConfigSync without requiring a Qt runtime."""
from __future__ import annotations

import json
import re
import tomllib
from pathlib import Path


def read_settings(requested: Path) -> tuple[bytes, dict]:
    ini = requested.with_name("settings.ini")
    path = ini if requested.name == "config.toml" and ini.is_file() else requested
    raw = path.read_bytes()
    text = raw.decode("utf-8-sig")
    if path.suffix != ".ini":
        return raw, tomllib.loads(text)

    sections = set()
    normalized = []
    for number, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line or line.startswith(("#", ";")):
            continue
        if line.startswith("["):
            header = line.split("#", 1)[0].rstrip()
            if not header.endswith("]") or header.startswith("[[") or header in sections:
                raise ValueError(f"Invalid or duplicate section on line {number}")
            sections.add(header)
            if header == "[General]":
                if len(sections) != 1:
                    raise ValueError("General must be the first section")
                continue
            match = re.fullmatch(r"\[(.+)/[0-9]+\]", header)
            normalized.append("[[" + match[1] + "]]" if match else header)
            continue
        key, sep, value = line.partition("=")
        if not sections or not sep:
            raise ValueError(f"Invalid INI entry on line {number}")
        value = value.strip()
        if not value.startswith(("'", '"', "[", "{")):
            value = value.split("#", 1)[0].strip()
            if not re.fullmatch(r"true|false|[+-]?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?", value):
                value = json.dumps(value, ensure_ascii=False)
        normalized.append(key + "=" + value)
    config = tomllib.loads("\n".join(normalized))
    if config.get("schema_version") != 1:
        raise ValueError("Unsupported settings.ini schema")
    return raw, config
