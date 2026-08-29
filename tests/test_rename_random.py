#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Deterministic differential checks for exclusive atomic note rename."""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import random
import stat
import subprocess
import sys
import tempfile


def run(binary: str, *arguments: str, expected: int = 0) -> subprocess.CompletedProcess[bytes]:
    result = subprocess.run(
        [binary, *arguments],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
        env={**os.environ, "LC_ALL": "C.UTF-8", "LANG": "C.UTF-8"},
    )
    if result.returncode != expected:
        raise AssertionError(
            f"unexpected status {result.returncode}, expected {expected}: "
            f"{result.stderr.decode('utf-8', 'replace')}"
        )
    return result


def main() -> int:
    if len(sys.argv) != 2:
        raise SystemExit("usage: test_rename_random.py SYNAPSE_EDITOR")
    binary = os.path.abspath(sys.argv[1])
    randomizer = random.Random(0xA70B1C)
    tokens = ["alpha", " ", "\n", "\r\n", "é", "🚀", "[[unchanged]]", "---", "# "]

    with tempfile.TemporaryDirectory(prefix="synapse-editor-rename-random.") as temporary:
        root = Path(temporary)
        vault = root / "vault"
        vault.mkdir(mode=0o700)
        parents = [vault, vault / "source", vault / "target", vault / "sp ace",
                   vault / "δοκιμή"]
        for parent in parents[1:]:
            parent.mkdir(mode=0o700)

        for sequence in range(64):
            source_parent = parents[randomizer.randrange(len(parents))]
            destination_parent = parents[randomizer.randrange(len(parents))]
            source_name = f"Original {sequence:02d} é.md"
            destination_name = f"Renamed {sequence:02d} 🚀.md"
            source = source_parent / source_name
            destination = destination_parent / destination_name
            source_id = str(source.relative_to(vault))
            destination_id = str(destination.relative_to(vault))
            content = "".join(randomizer.choice(tokens)
                              for _ in range(randomizer.randrange(0, 96))).encode("utf-8")
            source.write_bytes(content)
            mode = 0o600 if sequence % 2 == 0 else 0o640
            source.chmod(mode)
            before = source.stat()
            digest = hashlib.sha256(content).hexdigest()

            preview_raw = run(binary, "rename", str(vault), source_id,
                              destination_id, "--base-sha256", digest,
                              "--format", "json").stdout
            preview = json.loads(preview_raw)
            expected_keys = {"schema", "sourceNoteId", "destinationNoteId",
                             "sourceSha256", "sourceBytes", "renamed"}
            assert set(preview) == expected_keys
            assert preview["schema"] == "synapse.editor.rename/v1"
            assert preview["sourceNoteId"] == source_id
            assert preview["destinationNoteId"] == destination_id
            assert preview["sourceSha256"] == digest
            assert preview["sourceBytes"] == len(content)
            assert preview["renamed"] is False
            assert source.read_bytes() == content and not destination.exists()
            assert str(vault).encode() not in preview_raw

            receipt = json.loads(run(binary, "rename", str(vault), source_id,
                                     destination_id, "--base-sha256", digest,
                                     "--write", "--format", "json").stdout)
            assert receipt == {**preview, "renamed": True}
            assert not source.exists() and destination.read_bytes() == content
            after = destination.stat()
            assert (after.st_dev, after.st_ino) == (before.st_dev, before.st_ino)
            assert stat.S_IMODE(after.st_mode) == mode and after.st_nlink == 1

            occupied = source_parent / f"Occupied {sequence:02d}.md"
            occupied.write_bytes(b"must not replace\n")
            occupied.chmod(0o600)
            run(binary, "rename", str(vault), destination_id,
                str(occupied.relative_to(vault)), "--base-sha256", digest,
                "--write", expected=3)
            assert destination.read_bytes() == content
            assert occupied.read_bytes() == b"must not replace\n"

        sample = parents[1] / "Sample.md"
        sample.write_bytes(b"# inert\n")
        sample.chmod(0o600)
        digest = hashlib.sha256(sample.read_bytes()).hexdigest()
        invalid_ids = [
            "../outside.md", "/absolute.md", "a//b.md", "./dot.md",
            "missing-extension", "source/../escape.md", "source/control\n.md",
            ".md", ".hidden.md", ".obsidian/Hidden.md", "trailing.md/",
        ]
        for note_id in invalid_ids:
            run(binary, "rename", str(vault), "source/Sample.md", note_id,
                "--base-sha256", digest, "--write", expected=1)
        for note_id in invalid_ids:
            run(binary, "rename", str(vault), note_id, "target/Unused.md",
                "--base-sha256", digest, "--write", expected=1)
        run(binary, "rename", str(vault), "source/Sample.md", "source/Sample.md",
            "--base-sha256", digest, "--write", expected=1)
        assert sample.read_bytes() == b"# inert\n"
        assert not (root / "outside.md").exists()
        assert not any(path.name.startswith(".synapse-editor-")
                       for path in vault.rglob("*"))

    print("synapse-editor randomized rename tests: PASS (64 sequences)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
