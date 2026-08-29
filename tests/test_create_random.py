#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Deterministic differential checks for exclusive note creation."""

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
        raise SystemExit("usage: test_create_random.py SYNAPSE_EDITOR")
    binary = os.path.abspath(sys.argv[1])
    randomizer = random.Random(0xC0E47E)
    tokens = ["alpha", " ", "\n", "\r\n", "é", "🚀", "[[future]]", "---", "# "]

    with tempfile.TemporaryDirectory(prefix="synapse-editor-create-random.") as temporary:
        root = Path(temporary)
        vault = root / "vault"
        inputs = root / "inputs"
        vault.mkdir(mode=0o700)
        inputs.mkdir(mode=0o700)
        parents = [vault, vault / "folder", vault / "sp ace", vault / "δοκιμή"]
        for parent in parents[1:]:
            parent.mkdir(mode=0o700)

        for sequence in range(64):
            parent = parents[randomizer.randrange(len(parents))]
            relative_parent = parent.relative_to(vault)
            name = f"Note {sequence:02d} é.md"
            note_id = str(relative_parent / name) if relative_parent.parts else name
            text = "".join(randomizer.choice(tokens)
                           for _ in range(randomizer.randrange(0, 96)))
            content = text.encode("utf-8")
            content_file = inputs / f"content-{sequence:02d}"
            content_file.write_bytes(content)
            content_file.chmod(0o600)

            preview_raw = run(binary, "create", str(vault), note_id,
                              "--content-file", str(content_file),
                              "--format", "json").stdout
            preview = json.loads(preview_raw)
            expected_keys = {"schema", "noteId", "sourceSha256", "sourceBytes",
                             "mode", "created"}
            assert set(preview) == expected_keys
            assert preview["schema"] == "synapse.editor.create/v1"
            assert preview["noteId"] == note_id
            assert preview["sourceSha256"] == hashlib.sha256(content).hexdigest()
            assert preview["sourceBytes"] == len(content)
            assert preview["mode"] == 0o600 and preview["created"] is False
            assert not (vault / note_id).exists()
            assert str(vault).encode() not in preview_raw

            receipt = json.loads(run(binary, "create", str(vault), note_id,
                                     "--content-file", str(content_file), "--write",
                                     "--format", "json").stdout)
            assert set(receipt) == expected_keys
            assert receipt == {**preview, "created": True}
            target = vault / note_id
            assert target.read_bytes() == content
            status = target.stat()
            assert stat.S_IMODE(status.st_mode) == 0o600 and status.st_nlink == 1

            changed = inputs / f"changed-{sequence:02d}"
            changed.write_bytes(b"must not replace\n")
            changed.chmod(0o600)
            run(binary, "create", str(vault), note_id,
                "--content-file", str(changed), "--write", expected=3)
            assert target.read_bytes() == content

        invalid_ids = [
            "../outside.md", "/absolute.md", "a//b.md", "./dot.md",
            "missing-extension", "folder/../escape.md", "folder/control\n.md",
            ".md", ".hidden.md", ".obsidian/Hidden.md", "trailing.md/",
        ]
        content_file = inputs / "invalid-id-content"
        content_file.write_bytes(b"# inert\n")
        content_file.chmod(0o600)
        for note_id in invalid_ids:
            run(binary, "create", str(vault), note_id,
                "--content-file", str(content_file), "--write", expected=1)

        assert not (root / "outside.md").exists()
        assert not any(path.name.startswith(".synapse-editor-")
                       for path in vault.rglob("*"))

    print("synapse-editor randomized create tests: PASS (64 sequences)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
