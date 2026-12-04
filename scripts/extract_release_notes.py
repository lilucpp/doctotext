#!/usr/bin/env python3
"""Extract release notes and a Full Changelog link for a git tag from ChangeLog."""

from __future__ import annotations

import argparse
import re
import subprocess
from pathlib import Path

INTRO_LINE = (
    "DocToText & DocToText-Enhanced (`doctotext-enh`): fast, pure C/C++ document "
    "parser and standalone offline PP-OCRv6 extractor (no JVM / no Python runtime)."
)


def extract_section(changelog_text: str, tag: str) -> tuple[list[str], str | None]:
    """Return formatted bullets for ``tag`` and the next ChangeLog version if present."""
    version = tag[1:] if tag.startswith("v") else tag
    header_re = re.compile(rf"^Version\s+{re.escape(version)}\s*:\s*$")
    next_header_re = re.compile(r"^Version\s+(\S.*?)\s*:\s*$")

    lines = changelog_text.splitlines()
    start_idx: int | None = None
    for idx, line in enumerate(lines):
        if header_re.match(line.strip()):
            start_idx = idx + 1
            break

    if start_idx is None:
        return [], None

    section_lines: list[str] = []
    next_version: str | None = None
    for line in lines[start_idx:]:
        m_next = next_header_re.match(line.strip())
        if m_next:
            next_version = m_next.group(1)
            break
        if line.startswith("\t* "):
            section_lines.append("- " + line[3:])
        elif line.startswith("\t"):
            section_lines.append("  " + line[1:])
        else:
            section_lines.append(line)

    while section_lines and not section_lines[0].strip():
        section_lines.pop(0)
    while section_lines and not section_lines[-1].strip():
        section_lines.pop()

    return section_lines, next_version


def detect_previous_tag(tag: str, fallback_version: str | None) -> str | None:
    """Resolve previous release tag via git history, falling back to ChangeLog order."""
    proc = subprocess.run(
        ["git", "describe", "--tags", "--abbrev=0", "--match", "v[0-9]*", f"{tag}^"],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode == 0:
        prev = proc.stdout.strip()
        if prev and prev != tag:
            return prev

    if fallback_version:
        return fallback_version if fallback_version.startswith("v") else f"v{fallback_version}"
    return None


def build_release_notes(
    changelog_text: str,
    tag: str,
    repo: str | None,
    prev_tag: str | None = None,
) -> str:
    """Build deterministic Markdown release notes with intro, highlights, and compare link."""
    bullets, fallback_version = extract_section(changelog_text, tag)
    resolved_prev = prev_tag or detect_previous_tag(tag, fallback_version)

    parts: list[str] = [f"## DocToText {tag}", "", INTRO_LINE]
    if bullets:
        parts.extend(["", "### What's Changed", "", *bullets])
    if repo and resolved_prev:
        parts.extend(
            [
                "",
                f"**Full Changelog**: [{resolved_prev}...{tag}](https://github.com/{repo}/compare/{resolved_prev}...{tag})",
            ]
        )
    return "\n".join(parts) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tag", required=True, help="Release tag name (e.g. v5.1.7)")
    parser.add_argument("--repo", default="", help="GitHub repository slug (owner/name)")
    parser.add_argument("--prev-tag", default="", help="Optional previous release tag override")
    parser.add_argument("--changelog", default="ChangeLog", help="Path to ChangeLog file")
    parser.add_argument("--output", required=True, help="Output Markdown path")
    args = parser.parse_args()

    changelog_path = Path(args.changelog)
    changelog_text = changelog_path.read_text(encoding="utf-8") if changelog_path.is_file() else ""
    notes = build_release_notes(
        changelog_text,
        args.tag,
        args.repo.strip() or None,
        args.prev_tag.strip() or None,
    )
    Path(args.output).write_text(notes, encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
