#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Deterministic differential checks for bounded exclusive attachment import."""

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
        raise SystemExit("usage: test_attachment_random.py SYNAPSE_EDITOR")
    binary = os.path.abspath(sys.argv[1])
    randomizer = random.Random(0xA77AC4)

    with tempfile.TemporaryDirectory(prefix="synapse-editor-attachment-random.") as temporary:
        root = Path(temporary)
        root.chmod(0o700)
        vault = root / "vault"
        source_root = root / "sources"
        vault.mkdir(mode=0o700)
        source_root.mkdir(mode=0o700)
        parents = [vault, vault / "assets", vault / "sp ace", vault / "δοκιμή"]
        for parent in parents[1:]:
            parent.mkdir(mode=0o700)

        for sequence in range(64):
            size = randomizer.randrange(0, 64 * 1024)
            content = randomizer.randbytes(size)
            source = source_root / f"source-{sequence:02d}.bin"
            source.write_bytes(content)
            source.chmod(0o600)
            parent = parents[randomizer.randrange(len(parents))]
            destination = parent / f"Attachment {sequence:02d} 🚀.bin"
            attachment_id = str(destination.relative_to(vault))
            digest = hashlib.sha256(content).hexdigest()

            preview_raw = run(
                binary, "import-attachment", str(vault), attachment_id,
                "--source-file", str(source), "--collision", "fail",
                "--format", "json",
            ).stdout
            preview = json.loads(preview_raw)
            expected_keys = {
                "schema", "attachmentId", "sourceSha256", "sourceBytes",
                "mode", "collision", "imported", "deduplicated",
            }
            assert set(preview) == expected_keys
            assert preview["schema"] == "synapse.editor.attachment-import/v1"
            assert preview["attachmentId"] == attachment_id
            assert preview["sourceSha256"] == digest
            assert preview["sourceBytes"] == len(content)
            assert preview["mode"] == 0o600 and preview["collision"] == "fail"
            assert preview["imported"] is False and preview["deduplicated"] is False
            assert not destination.exists() and str(vault).encode() not in preview_raw

            receipt = json.loads(run(
                binary, "import-attachment", str(vault), attachment_id,
                "--source-file", str(source), "--source-sha256", digest,
                "--collision", "fail", "--write", "--format", "json",
            ).stdout)
            assert receipt == {**preview, "imported": True}
            assert destination.read_bytes() == content
            status = destination.stat()
            assert stat.S_IMODE(status.st_mode) == 0o600 and status.st_nlink == 1

            deduplicated = json.loads(run(
                binary, "import-attachment", str(vault), attachment_id,
                "--source-file", str(source), "--source-sha256", digest,
                "--collision", "deduplicate", "--write", "--format", "json",
            ).stdout)
            assert deduplicated == {
                **preview,
                "collision": "deduplicate",
                "deduplicated": True,
            }
            run(
                binary, "import-attachment", str(vault), attachment_id,
                "--source-file", str(source), "--source-sha256", digest,
                "--collision", "fail", "--write", expected=3,
            )
            assert destination.read_bytes() == content

        sample = source_root / "sample.bin"
        sample.write_bytes(b"sample\x00bytes")
        sample.chmod(0o600)
        digest = hashlib.sha256(sample.read_bytes()).hexdigest()
        invalid_ids = [
            "../outside.bin", "/absolute.bin", "a//b.bin", "./dot.bin",
            "folder/../escape.bin", "control\n.bin", ".hidden.bin",
            ".obsidian/Hidden.bin", "Note.md", "NOTE.MD", "trailing.bin/",
        ]
        for attachment_id in invalid_ids:
            run(
                binary, "import-attachment", str(vault), attachment_id,
                "--source-file", str(sample), "--source-sha256", digest,
                "--collision", "fail", "--write", expected=1,
            )
        run(
            binary, "import-attachment", str(vault), "assets/stale.bin",
            "--source-file", str(sample), "--source-sha256", "0" * 64,
            "--collision", "fail", "--write", expected=3,
        )
        assert not (root / "outside.bin").exists()
        assert not any(path.name.startswith(".synapse-editor-")
                       for path in vault.rglob("*"))

    print("synapse-editor randomized attachment tests: PASS (64 sequences)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
