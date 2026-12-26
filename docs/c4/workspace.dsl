// SPDX-License-Identifier: MIT
workspace "Synapse Editor" "Bounded, lossless C17 UTF-8 source-editing and vault-mutation CLI authority." {

    model {
        operator = person "Operator / Script" "Runs synapse-editor directly from a local shell or SSH session to inspect, edit, watch, or maintain notes."
        clients = softwareSystem "Synapse Doc / Knowledge / Files Clients" "Upstream Synapse tools that parse Markdown, compute semantic source ranges, and invoke synapse-editor via direct argv JSON contracts." "External"
        vaultFs = softwareSystem "Local Vault & Source Filesystem" "User-owned POSIX filesystem storing Markdown notes, attachments, plans, and extended attributes; must support renameat2, flock, and fsync." "External"
        linuxKernel = softwareSystem "Linux Kernel Services" "Provides descriptor-relative O_NOFOLLOW traversal, renameat2(RENAME_EXCHANGE/RENAME_NOREPLACE), inotify via /proc/self/fd, getrandom, and CLOCK_MONOTONIC." "External"

        editor = softwareSystem "Synapse Editor" "Single-binary C17 CLI authority for lossless half-open byte-range editing, CAS-verified atomic single/multi-file writes, safe vault mutations, and bounded watching." {
            cli = container "CLI Front End (src/main.c)" "Parses direct argv for inspect, apply, create, rename, rewrite-backlinks, import-attachment, and watch; enforces --write gating and exit codes 0/1/2/3." "C17"
            planCodec = container "Plan & Contract Codec (src/plan.c)" "Validates exact-major synapse.editor.plan/v1 inputs via json-c (depth 64) and serializes path-free JSON receipts (<= 64 MiB)." "C17, json-c"
            bufferCore = container "Lossless Buffer Core (src/editor.c)" "Maintains valid non-NUL UTF-8 byte buffer (<= 16 MiB), checks code-point boundaries, computes EVP SHA-256 digests, and manages bounded undo/redo stacks (<= 64 MiB, <= 4,096 ops)." "C17, OpenSSL libcrypto"
            txEngine = container "Multi-File Transaction Engine (src/transaction.c)" "Loads synapse.editor.backlink-rewrite-plan/v1 (1-1,024 files, <= 4,096 ops, <= 64 MiB), acquires non-blocking vault flock, stages all results, exchanges sequentially, and rolls back in reverse." "C17, json-c"
            fileAuth = container "POSIX/Linux File & Watch Authority (src/file.c)" "Performs O_NOFOLLOW traversal, single-link/euid checks, bounded xattr copies, getrandom mode-0600 temporaries, renameat2 atomic publication, and monotonic inotify watching." "C17, Linux syscalls"
        }

        operator -> cli "Invokes subcommands over local CLI / SSH" "Direct argv / stdout / stderr"
        clients -> cli "Submits edit/backlink plans and reads exact-major JSON receipts" "Direct argv / synapse.editor.*/v1 JSON"
        cli -> planCodec "Dispatches plan execution and receipt serialization" "In-process C calls"
        cli -> bufferCore "Opens buffer and inspects digest/size" "In-process C calls"
        cli -> txEngine "Loads and executes multi-file backlink transactions" "In-process C calls"
        cli -> fileAuth "Executes create, rename, import-attachment, save, and watch" "In-process C calls"
        planCodec -> bufferCore "Applies replace, undo, and redo operations" "In-process C calls"
        planCodec -> fileAuth "Reads bounded regular plan files" "In-process C calls"
        txEngine -> bufferCore "Validates UTF-8 boundaries and computes SHA-256 digests" "In-process C calls"
        txEngine -> fileAuth "Opens vault/parents, stages temps, exchanges names, verifies" "In-process C calls"
        fileAuth -> vaultFs "Reads/writes user-owned regular files, xattrs, and mode-0600 temps" "POSIX/Linux VFS I/O + fsync"
        fileAuth -> linuxKernel "Invokes openat(O_NOFOLLOW), renameat2, flock, getrandom, inotify" "Linux syscalls"
    }

    views {
        systemContext editor "SystemContext" "Business and technical context for Synapse Editor." {
            include *
            autoLayout
        }

        container editor "Containers" "Level 1 internal modules of the synapse-editor C17 executable." {
            include *
            autoLayout
        }

        styles {
            element "Person" {
                shape Person
                background "#0f4c81"
                color "#ffffff"
            }
            element "Software System" {
                background "#1f6fb2"
                color "#ffffff"
            }
            element "External" {
                background "#64748b"
                color "#ffffff"
            }
            element "Container" {
                background "#2b7ec4"
                color "#ffffff"
            }
        }
    }
}
