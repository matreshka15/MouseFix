#!/usr/bin/env python3
"""Fail when a release-visible copy of the MouseFix version has drifted.

``MouseFix/version_defs.h`` is the single source of truth. This checker reads
MAJOR/MINOR/PATCH from it and requires the same ``X.Y.Z`` in:

* the current-version sentence of README.md and README.zh-CN.md;
* the top release heading of CHANGELOG.md;
* the ``@VERSION@`` placeholder of packaging/AppxManifest.template.xml.

It runs from the repository root with the standard library only, so the
windows-2022 CI runner's stock Python is enough:

    python tools/check_versions.py
    python tools/check_versions.py --root <repo>

Prints ``OK: X.Y.Z`` and exits 0 on success; every mismatch is listed and the
process exits 1 otherwise.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

HEADER_RELATIVE = Path("MouseFix") / "version_defs.h"
README_RELATIVE = Path("README.md")
README_ZH_RELATIVE = Path("README.zh-CN.md")
CHANGELOG_RELATIVE = Path("CHANGELOG.md")
MANIFEST_RELATIVE = Path("packaging") / "AppxManifest.template.xml"

# The "this is the version I am running" sentence in each README. Keeping both
# spellings here lets either language drift on its own and still fail the gate.
CURRENT_VERSION_PATTERNS = (
    re.compile(r"Currently\s+(\d+\.\d+\.\d+)"),
    re.compile(r"当前版本\s*[:：]?\s*(\d+\.\d+\.\d+)"),
)
CHANGELOG_HEADING_PATTERN = re.compile(r"^##\s+(\d+\.\d+\.\d+)(?:\s|$)", re.MULTILINE)
IDENTITY_ELEMENT_PATTERN = re.compile(r"<Identity\b[^>]*>", re.DOTALL)
IDENTITY_VERSION_PATTERN = re.compile(r'Version\s*=\s*"([^"]*)"')
MACRO_PATTERN_TEMPLATE = r"#define\s+APP_VERSION_%s\s+(\d+)"


class VersionFileError(Exception):
    """A file needed for the check could not be read."""


def read_text(root: Path, relative: Path) -> str:
    """Read a repository file as UTF-8, tolerating a BOM."""
    path = root / relative
    try:
        return path.read_text(encoding="utf-8-sig")
    except OSError as exc:
        raise VersionFileError(f"{relative.as_posix()}: cannot read file ({exc})") from exc


def read_header_version(root: Path) -> str:
    """Return ``MAJOR.MINOR.PATCH`` from MouseFix/version_defs.h."""
    text = read_text(root, HEADER_RELATIVE)
    parts = []
    for macro in ("MAJOR", "MINOR", "PATCH"):
        match = re.search(MACRO_PATTERN_TEMPLATE % macro, text)
        if not match:
            raise VersionFileError(
                f"{HEADER_RELATIVE.as_posix()}: APP_VERSION_{macro} is missing"
            )
        parts.append(match.group(1))
    return ".".join(parts)


def check_current_version(
    root: Path, relative: Path, expected: str, problems: list[str]
) -> None:
    """Require every current-version sentence in a README to say ``expected``."""
    text = read_text(root, relative)
    found = []
    for pattern in CURRENT_VERSION_PATTERNS:
        found.extend(match.group(1) for match in pattern.finditer(text))

    if not found:
        problems.append(
            f"{relative.as_posix()}: no current-version sentence "
            f"(expected 'Currently {expected}' or '当前版本 {expected}')"
        )
        return

    for version in sorted(set(found)):
        if version != expected:
            problems.append(
                f"{relative.as_posix()}: current version is {version}, "
                f"expected {expected}"
            )


def check_changelog(root: Path, expected: str, problems: list[str]) -> None:
    """Require the top ``## X.Y.Z`` heading of CHANGELOG.md to be ``expected``."""
    text = read_text(root, CHANGELOG_RELATIVE)
    match = CHANGELOG_HEADING_PATTERN.search(text)
    if not match:
        problems.append(
            f"{CHANGELOG_RELATIVE.as_posix()}: no '## X.Y.Z' release heading"
        )
        return

    version = match.group(1)
    if version != expected:
        problems.append(
            f"{CHANGELOG_RELATIVE.as_posix()}: top release heading is {version}, "
            f"expected {expected}"
        )


def check_manifest(root: Path, expected: str, problems: list[str]) -> None:
    """Require the manifest template to keep using the ``@VERSION@`` placeholder."""
    text = read_text(root, MANIFEST_RELATIVE)
    identity = IDENTITY_ELEMENT_PATTERN.search(text)
    if not identity:
        problems.append(
            f"{MANIFEST_RELATIVE.as_posix()}: no <Identity> element"
        )
        return

    version = IDENTITY_VERSION_PATTERN.search(identity.group(0))
    if not version:
        problems.append(
            f"{MANIFEST_RELATIVE.as_posix()}: <Identity> has no Version attribute"
        )
        return

    value = version.group(1)
    if value != "@VERSION@":
        problems.append(
            f"{MANIFEST_RELATIVE.as_posix()}: Identity Version is {value!r}, "
            f"expected the @VERSION@ placeholder (packaging fills it from "
            f"{HEADER_RELATIVE.as_posix()}; a hard-coded {expected} would drift "
            f"on the next version bump)"
        )


def collect_problems(root: Path) -> tuple[str, list[str]]:
    """Check every release file and return the header version plus problems."""
    problems: list[str] = []
    try:
        version = read_header_version(root)
    except VersionFileError as exc:
        problems.append(str(exc))
        return "unknown", problems

    for relative in (README_RELATIVE, README_ZH_RELATIVE):
        try:
            check_current_version(root, relative, version, problems)
        except VersionFileError as exc:
            problems.append(str(exc))

    for check in (check_changelog, check_manifest):
        try:
            check(root, version, problems)
        except VersionFileError as exc:
            problems.append(str(exc))

    return version, problems


def main(argv: list[str] | None = None) -> int:
    default_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(
        description="Check that every release-visible MouseFix version agrees."
    )
    parser.add_argument(
        "--root",
        type=Path,
        default=default_root,
        help="repository root (default: the checkout containing this script)",
    )
    args = parser.parse_args(argv)
    root = args.root.resolve()

    version, problems = collect_problems(root)
    if problems:
        print(f"Version check FAILED for {root}:", file=sys.stderr)
        for problem in problems:
            print(f"  - {problem}", file=sys.stderr)
        return 1

    print(f"OK: {version}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
