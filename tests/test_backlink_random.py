#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import hashlib
import json
import os
import pathlib
import random
import stat
import subprocess
import sys
import tempfile

BINARY = os.path.realpath(sys.argv[1])
RANDOM = random.Random(0xBACC11)


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def write_private(path: pathlib.Path, data: bytes) -> None:
    path.write_bytes(data)
    path.chmod(0o600)


def apply_operations(data: bytes, operations: list[dict]) -> bytes:
    result = data
    for operation in reversed(operations):
        start = operation["startByte"]
        end = operation["endByte"]
        assert result[start:end] == operation["before"].encode()
        result = result[:start] + operation["text"].encode() + result[end:]
    return result


def make_plan(vault: pathlib.Path, replacements: dict[str, str], suffix: str) -> tuple[pathlib.Path, dict[str, bytes]]:
    files = []
    expected = {}
    for note_id in sorted(replacements):
        path = vault / note_id
        data = path.read_bytes()
        before = b"Old target"
        operations = []
        cursor = 0
        while True:
            start = data.find(before, cursor)
            if start < 0:
                break
            operations.append({
                "startByte": start,
                "endByte": start + len(before),
                "before": before.decode(),
                "text": replacements[note_id],
            })
            cursor = start + len(before)
        assert operations
        expected[note_id] = apply_operations(data, operations)
        files.append({
            "noteId": note_id,
            "baseSha256": digest(data),
            "baseBytes": len(data),
            "operations": operations,
        })
    value = {
        "schema": "synapse.editor.backlink-rewrite-plan/v1",
        "sourceNoteId": "Old target.md",
        "destinationNoteId": "folder/New target.md",
        "files": files,
    }
    path = vault.parent / f"plan-{suffix}.json"
    write_private(path, json.dumps(value, ensure_ascii=False,
                                   separators=(",", ":")).encode())
    return path, expected


def command(vault: pathlib.Path, plan: pathlib.Path, write: bool = False) -> subprocess.CompletedProcess:
    arguments = [BINARY, "rewrite-backlinks", str(vault), "--plan", str(plan)]
    if write:
        arguments.append("--write")
    arguments += ["--format", "json"]
    return subprocess.run(arguments, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, check=False)


def assert_no_temporaries(vault: pathlib.Path) -> None:
    assert not list(vault.rglob(".synapse-editor-*.tmp"))


for sequence in range(64):
    with tempfile.TemporaryDirectory(prefix="synapse-backlink-random-") as temporary:
        root = pathlib.Path(temporary)
        root.chmod(0o700)
        vault = root / "vault"
        vault.mkdir(mode=0o700)
        (vault / "folder").mkdir(mode=0o700)
        replacements = {}
        file_count = 1 + RANDOM.randrange(8)
        for index in range(file_count):
            note_id = f"Note-{index:02d}.md"
            occurrence_count = 1 + RANDOM.randrange(6)
            pieces = [b"\xef\xbb\xbf" if index == 0 and sequence % 3 == 0 else b""]
            for occurrence in range(occurrence_count):
                pieces.append(f"prefix-{sequence}-{index}-{occurrence} caf\u00e9 \r\n".encode())
                pieces.append(b"Old target")
                pieces.append(" 🚀 [[opaque]]\n".encode())
            data = b"".join(pieces)
            write_private(vault / note_id, data)
            replacements[note_id] = f"folder/New target {sequence}-{index}"
        plan, expected = make_plan(vault, replacements, str(sequence))
        before = {note_id: (vault / note_id).read_bytes() for note_id in replacements}

        preview = command(vault, plan)
        assert preview.returncode == 0, preview.stderr.decode()
        packet = json.loads(preview.stdout)
        assert set(packet) == {"schema", "sourceNoteId", "destinationNoteId",
                               "planSha256", "files", "replacements", "wrote",
                               "results"}
        assert packet["schema"] == "synapse.editor.backlink-rewrite/v1"
        assert packet["sourceNoteId"] == "Old target.md"
        assert packet["destinationNoteId"] == "folder/New target.md"
        assert packet["planSha256"] == digest(plan.read_bytes())
        assert packet["files"] == file_count
        assert packet["replacements"] == sum(
            len(item["operations"]) for item in json.loads(plan.read_text())["files"])
        assert packet["wrote"] is False
        assert [item["noteId"] for item in packet["results"]] == sorted(replacements)
        for item in packet["results"]:
            assert set(item) == {"noteId", "baseSha256", "resultSha256",
                                 "baseBytes", "resultBytes", "replacements"}
            note_id = item["noteId"]
            assert item["baseSha256"] == digest(before[note_id])
            assert item["resultSha256"] == digest(expected[note_id])
            assert item["baseBytes"] == len(before[note_id])
            assert item["resultBytes"] == len(expected[note_id])
            assert (vault / note_id).read_bytes() == before[note_id]
        assert str(vault) not in preview.stdout.decode()

        written = command(vault, plan, True)
        assert written.returncode == 0, written.stderr.decode()
        receipt = json.loads(written.stdout)
        assert receipt["wrote"] is True
        assert receipt["planSha256"] == packet["planSha256"]
        for note_id, result in expected.items():
            path = vault / note_id
            assert path.read_bytes() == result
            assert stat.S_IMODE(path.stat().st_mode) == 0o600
            assert path.stat().st_nlink == 1
        assert_no_temporaries(vault)

# A stale member rejects the whole transaction before another file is changed.
with tempfile.TemporaryDirectory(prefix="synapse-backlink-stale-") as temporary:
    root = pathlib.Path(temporary); root.chmod(0o700)
    vault = root / "vault"; vault.mkdir(mode=0o700)
    for name in ("A.md", "B.md"):
        write_private(vault / name, f"{name} -> Old target\n".encode())
    plan, _ = make_plan(vault, {"A.md": "New", "B.md": "New"}, "stale")
    before_a = (vault / "A.md").read_bytes()
    write_private(vault / "B.md", b"external change -> Old target\n")
    stale_b = (vault / "B.md").read_bytes()
    result = command(vault, plan, True)
    assert result.returncode == 3
    assert (vault / "A.md").read_bytes() == before_a
    assert (vault / "B.md").read_bytes() == stale_b
    assert_no_temporaries(vault)

# Competing transactions have exactly one all-file winner.
for sequence in range(20):
    with tempfile.TemporaryDirectory(prefix="synapse-backlink-race-") as temporary:
        root = pathlib.Path(temporary); root.chmod(0o700)
        vault = root / "vault"; vault.mkdir(mode=0o700)
        for name in ("A.md", "B.md", "C.md"):
            write_private(vault / name, f"{name}: Old target and Old target\n".encode())
        plan_a, expected_a = make_plan(vault, {name: "Winner A" for name in
                                               ("A.md", "B.md", "C.md")}, "race-a")
        plan_b, expected_b = make_plan(vault, {name: "Winner B" for name in
                                               ("A.md", "B.md", "C.md")}, "race-b")
        first = subprocess.Popen([BINARY, "rewrite-backlinks", str(vault),
                                  "--plan", str(plan_a), "--write", "--format", "json"],
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        second = subprocess.Popen([BINARY, "rewrite-backlinks", str(vault),
                                   "--plan", str(plan_b), "--write", "--format", "json"],
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        first_output = first.communicate()
        second_output = second.communicate()
        assert sorted((first.returncode, second.returncode)) == [0, 3], (
            first.returncode, second.returncode, first_output, second_output)
        observed = {name: (vault / name).read_bytes()
                    for name in ("A.md", "B.md", "C.md")}
        assert observed == expected_a or observed == expected_b
        assert_no_temporaries(vault)

# Unsafe source identities and malformed plans fail without touching data.
with tempfile.TemporaryDirectory(prefix="synapse-backlink-hostile-") as temporary:
    root = pathlib.Path(temporary); root.chmod(0o700)
    vault = root / "vault"; vault.mkdir(mode=0o700)
    write_private(vault / "Safe.md", b"Old target\n")
    os.symlink("Safe.md", vault / "Link.md")
    for note_id in ("Link.md",):
        data = (vault / "Safe.md").read_bytes()
        value = {"schema": "synapse.editor.backlink-rewrite-plan/v1",
                 "sourceNoteId": "Old.md", "destinationNoteId": "New.md",
                 "files": [{"noteId": note_id, "baseSha256": digest(data),
                            "baseBytes": len(data), "operations": [{
                                "startByte": 0, "endByte": 10,
                                "before": "Old target", "text": "New"}]}]}
        plan = root / "unsafe.json"
        write_private(plan, json.dumps(value, separators=(",", ":")).encode())
        assert command(vault, plan, True).returncode == 3
        assert (vault / "Safe.md").read_bytes() == data
    value = json.loads(plan.read_text())
    value["files"][0]["noteId"] = "Safe.md"
    value["files"][0]["operations"].append(
        {"startByte": 0, "endByte": 10, "before": "Old target", "text": "Other"})
    write_private(plan, json.dumps(value, separators=(",", ":")).encode())
    assert command(vault, plan, True).returncode == 1
    assert (vault / "Safe.md").read_bytes() == b"Old target\n"
    assert_no_temporaries(vault)

print("synapse.editor.backlink-rewrite/v1 randomized transactions: PASS")
