# dupefind

[![build](https://github.com/HiX5eT/dupefind/actions/workflows/build.yml/badge.svg)](https://github.com/HiX5eT/dupefind/actions/workflows/build.yml)
![platform](https://img.shields.io/badge/platform-Windows-0078D6)
![C++17](https://img.shields.io/badge/C%2B%2B-17-00599C)
[![license](https://img.shields.io/badge/license-MIT-green)](LICENSE)

A fast, dependency-free duplicate-file finder and disk-space reporter for Windows.
One console executable, written in C++17.

`dupefind` answers three questions:

- **Where did my disk space go?** — recursive folder sizes, largest files, and a breakdown by file type.
- **Which files are duplicates?** — groups identical files using size, a 64 KB prefix hash, and a full SHA-256.
- **What can I safely delete?** — a dry-run cleanup plan that keeps one copy, or moves duplicates to a quarantine folder instead of deleting them.

```
dupefind scan  <folder>    what is big, and how much is duplicated
dupefind dupes <folder>    list duplicate groups
dupefind clean <folder>    dry-run plan, then delete or quarantine
```

## Install

**Option 1 — download:** grab `dupefind.exe` (Windows x64) from the
[latest release](https://github.com/HiX5eT/dupefind/releases/latest). It is a
single, self-contained binary — no DLLs, no runtime to install.

**Option 2 — build from source:** see [Build and test](#build-and-test).

## Quick start

Run these from the folder that contains `dupefind.exe`:

```powershell
# See where the space went
.\dupefind.exe scan C:\Users\You\Downloads

# List every duplicate group
.\dupefind.exe dupes C:\Users\You\Downloads

# Look before you leap: clean is a dry run by default
.\dupefind.exe clean C:\Users\You\Downloads

# Apply the plan (asks for confirmation)
.\dupefind.exe clean C:\Users\You\Downloads --apply

# Safer alternative: move duplicates to another folder, preserving paths
.\dupefind.exe clean C:\Users\You\Downloads --quarantine D:\dupes --apply --yes
```

In `cmd.exe`, the quoted examples work the same:

```bat
dupefind scan "%USERPROFILE%\Downloads"
dupefind clean "%USERPROFILE%\Downloads" --min-size 10m
```

**Double-click or drag & drop.** Double-clicking `dupefind.exe` opens a prompt
where you can paste a folder path; dropping a folder onto the executable runs a
scan on it. The window stays open until you press Enter, so the report does not
disappear.

## Commands

### `scan <folder>`

Scans one folder tree and prints a summary: file/folder counts, total size,
duplicate statistics, the largest files, the largest folders, and a breakdown
by file extension. It never modifies anything.

```powershell
.\dupefind.exe scan C:\Users\You\Downloads --top 5
```

```text
dupefind 1.0.3  duplicate & disk space finder

  Root           C:\Users\You\Downloads
  Files          12,431
  Folders        1,208
  Total size     18.42 GB
  Elapsed        1.87 s

Duplicates  (files >= 4.00 KB)
  Groups         42
  Extra copies   57
  Reclaimable    3.11 GB

Largest files
    1     3.00 GB  videos\holiday.mp4
    2     1.20 GB  backups\old-laptop.zip
    ...

Largest folders
    1     6.00 GB  videos
    2     2.40 GB  backups
    ...

By file type
  .mp4           9.20 GB   14 files
  .zip           3.40 GB    6 files
  ...
```

### `dupes <folder>`

Same scan, but prints only the duplicate groups, largest waste first. Each group
shows the size of one copy, how many copies exist, and the reclaimable total.

```powershell
.\dupefind.exe dupes C:\Users\You\Downloads
```

```text
2 groups, 2 extra copies, 3.11 MB reclaimable

1) 3.00 MB each x 2 copies  (3.00 MB reclaimable)
   C:\Users\You\Downloads\photos\holiday copy.jpg
   C:\Users\You\Downloads\photos\holiday.jpg

2) 112.30 KB each x 2 copies  (112.30 KB reclaimable)
   C:\Users\You\Downloads\docs\report (backup).txt
   C:\Users\You\Downloads\docs\report.txt
```

### `clean <folder>`

Builds a plan, shows exactly which copy will be kept and which files will be
removed, and touches nothing unless `--apply` is given.

```powershell
.\dupefind.exe clean C:\Users\You\Downloads
```

```text
Clean plan
  Root             C:\Users\You\Downloads
  Keep rule        first
  Duplicate groups 2
  Files to remove  2
  Space to free    3.11 MB

  1) 3.00 MB x 2, 3.00 MB reclaimable
     keep    C:\Users\You\Downloads\photos\holiday copy.jpg
     remove  C:\Users\You\Downloads\photos\holiday.jpg

  2) 112.30 KB x 2, 112.30 KB reclaimable
     keep    C:\Users\You\Downloads\docs\report (backup).txt
     remove  C:\Users\You\Downloads\docs\report.txt

Dry run: nothing was changed.
Run again with --apply to delete these files, or add --quarantine <dir> to move them instead.
```

Apply the plan:

```powershell
# Delete, with an interactive [y/N] confirmation
.\dupefind.exe clean C:\Users\You\Downloads --apply

# Unattended: no prompt
.\dupefind.exe clean C:\Users\You\Downloads --apply --yes

# Reversible: move duplicates into D:\dupes instead of deleting
.\dupefind.exe clean C:\Users\You\Downloads --quarantine D:\dupes --apply --yes
```

### `selftest`, `help`, `version`

```powershell
.\dupefind.exe selftest     # unit tests + in-process scan/duplicate engine test
.\dupefind.exe help         # usage summary
.\dupefind.exe --version    # prints "dupefind 1.0.3"
```

## Options

| Option | Applies to | Meaning |
| --- | --- | --- |
| `--min-size <size>` | all | Ignore files smaller than `size` (`4k`, `10m`, `1.5g`). Default `4k`. |
| `--top <n>` | scan, dupes | Rows in the largest-file/folder lists. Default `10`. |
| `--exclude <glob>` | all | Skip matching file/folder names or relative paths; repeatable. `*` and `?` supported. |
| `--threads <n>` | all | Hashing workers. Default: logical CPU count, capped at 16. Use `1` to hash on a single thread. |
| `--follow` | all | Follow directory symlinks/junctions. Off by default; cycle-safe. |
| `--json` | all | Machine-readable output instead of text. |
| `--no-color` | all | Disable ANSI colors. |
| `--apply` | clean | Actually delete or move files. Without it, `clean` is a dry run. |
| `--keep <rule>` | clean | Which copy to keep: `first` (default), `oldest`, or `newest`. |
| `--quarantine <dir>` | clean | Move duplicates into `<dir>` instead of deleting them. |
| `--yes`, `-y` | clean | Skip the confirmation prompt. |

Examples:

```powershell
# Only consider files of 100 MB or more, show the top 20
.\dupefind.exe scan D:\ --min-size 100m --top 20

# Ignore build artifacts and temp files
.\dupefind.exe scan D:\Projects --exclude node_modules --exclude .git --exclude "*.tmp"

# Keep the newest copy of every duplicate
.\dupefind.exe clean C:\Users\You\Downloads --keep newest --apply

# Write a machine-readable report
.\dupefind.exe scan C:\Users\You\Downloads --json > report.json

# Hash on a single thread (quieter on a busy or very slow disk)
.\dupefind.exe scan D:\Archive --threads 1
```

## How duplicate detection works

1. **Group by exact size.** A file with a unique size cannot be a duplicate.
2. **Hash the first 64 KB** of every file in a same-size group. This cheaply
   discards most candidates, especially for large media files.
3. **Hash the survivors completely** with SHA-256 and group by digest.

The full hash is always verified before a deletion or move, so a size or prefix
match alone can never cause a false positive.

Both hash stages run on a pool of worker threads (one per logical CPU by
default, capped at 16). Every worker reuses a single 1 MiB buffer and reads files
sequentially with the Win32 API, so a scan of a large tree does not allocate per
file and can keep both the CPU and the disk busy. `--threads` controls the pool
size; the result is identical for any value.

Folder sizes are aggregated recursively: a folder's total includes everything
below it.

## Performance

Hashing is CPU bound, so `dupefind` hashes with a worker pool. On a 16-core
machine, a warm scan of `C:\Windows\System32` (about 23,000 files, 9 GB) takes
roughly 1 second with the pool versus 11 seconds with a single thread. Two
details make the difference:

- Every worker reuses one 1 MiB buffer for the whole scan instead of allocating
  (and zeroing) a megabyte per file.
- Files are opened and read through the Win32 API with sequential-access hints,
  so the cache manager can read ahead.

On a slow spinning disk, extra threads can cause seek thrashing; use
`--threads 1` or `--threads 2` there.

## Safety model

`clean` is deliberately conservative:

- **Dry run by default.** Nothing is modified without `--apply`.
- **The keeper is never touched.** `--keep first` keeps the lexicographically
  first path; `--keep oldest` / `--keep newest` use the modification time.
- **Size is re-checked** immediately before each action. Files that changed
  since the scan are skipped.
- **No terminal, no prompt.** Without an interactive terminal and without
  `--yes`, the tool refuses to modify anything.
- **Filesystem roots are refused** as a `clean` target, so `clean C:\` cannot
  happen by accident.
- **`--quarantine <dir>`** moves files instead of deleting them, recreates the
  relative folder structure, and renames collisions with ` (2)`, ` (3)`, ...
- **`--exclude`** protects patterns such as `*.tmp`, `.git`, or `node_modules`.

Deleted files do **not** go to the Recycle Bin. Use `--quarantine` when you want
a reversible cleanup.

## JSON output

`scan --json` returns one object:

```json
{
  "version": "1.0.3",
  "root": "C:\\Users\\You\\Downloads",
  "scanned": { "files": 12431, "dirs": 1208, "bytes": 19782172672, "errors": 0, "seconds": 1.87 },
  "duplicates": {
    "groups": 42,
    "extra_copies": 57,
    "reclaimable_bytes": 3339198464,
    "min_size": 4096,
    "detail": [
      {
        "hash": "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08",
        "size": 3145728,
        "copies": 2,
        "reclaimable_bytes": 3145728,
        "files": ["C:\\Users\\You\\Downloads\\a.jpg", "C:\\Users\\You\\Downloads\\b.jpg"]
      }
    ]
  },
  "largest_files": [{ "path": "...", "bytes": 3145728 }],
  "largest_dirs":  [{ "path": "...", "bytes": 6442450944 }],
  "extensions":    [{ "ext": ".mp4", "bytes": 9878424780, "files": 14 }],
  "errors": []
}
```

`dupes --json` returns `group_count`, `extra_copies`, `reclaimable_bytes`, and
`groups`.

`clean --json` returns the plan for a dry run, or per-file results after
`--apply`:

```json
{
  "version": "1.0.3",
  "root": "C:\\Users\\You\\Downloads",
  "dry_run": false,
  "keep_rule": "first",
  "groups": 2,
  "files": 2,
  "bytes": 3261456,
  "removed": 2,
  "failed": 0,
  "actions": [
    { "action": "remove", "path": "C:\\...\\b.jpg", "size": 3145728, "ok": true }
  ]
}
```

## Exit codes

| Code | Meaning |
| --- | --- |
| `0` | Success |
| `1` | Runtime error (unreadable folder, refused operation, partial failure) |
| `2` | Bad usage (unknown option, missing argument) |
| `3` | Self-test failure |

## Build and test

Requirements: Windows 10/11, Visual Studio 2022+ with the **Desktop development
with C++** workload (or CMake 3.16+ with any C++17 compiler).

One-command build with the Visual Studio toolchain:

```powershell
.\build.ps1              # release build -> .\dupefind.exe
.\build.ps1 -RunTests    # build, then selftest + integration tests
```

Or with CMake:

```powershell
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Tests:

```powershell
.\dupefind.exe selftest                       # 17 unit checks + engine test
powershell -File tests\integration.ps1        # 57 end-to-end assertions
```

The integration suite creates real fixture trees and verifies JSON values,
`--top`, `--min-size`, `--exclude`, dry-run immutability, real deletion, keeper
selection, quarantine layout, the `oldest` rule, and error exit codes.

## Project layout

| File | What it does |
| --- | --- |
| `src/main.cpp` | Entry point (`wmain`), argument parsing, command dispatch, the whole `clean` workflow (planning, keeper choice, confirmation, delete/quarantine), and the built-in self-tests. |
| `src/scanner.h` / `scanner.cpp` | Iterative, error-tolerant directory walk; recursive folder sizes; symlink/junction and cycle handling; the three-stage duplicate detector with a parallel hashing pool. |
| `src/report.h` / `report.cpp` | Human-readable and JSON rendering of scan and duplicate results, including largest files/folders and extension totals. |
| `src/sha256.h` / `sha256.cpp` | Self-contained streaming SHA-256 used for content verification. |
| `src/util.h` / `util.cpp` | Size formatting and parsing (`4k`, `1.5 GB`), thousands separators, glob matching, JSON escaping, UTF-8/ANSI console setup, TTY detection. |
| `tests/integration.ps1` | End-to-end tests against the real executable and real files. |
| `build.ps1` | Locates Visual Studio via `vswhere`, builds with MSVC, optionally runs all tests. |
| `CMakeLists.txt` | Alternative CMake build; installs `dupefind` and registers the self-test with CTest. |
| `.github/workflows/build.yml` | CI: builds with CMake on `windows-latest` and runs the self-test. |
| `README.md`, `LICENSE`, `.gitignore` | Documentation, MIT license, build-artifact rules. |

## Troubleshooting

### The window opens and closes immediately

`dupefind` is a console application. Older builds print the usage text and exit
when double-clicked, so the window only flashes. v1.0.2 and later keep the
window open and offer an interactive prompt; you can also drag a folder onto
`dupefind.exe`, or run it from Command Prompt:

```bat
cd C:\path\to\dupefind
dupefind scan "C:\Users\You\Downloads"
```

### Windows SmartScreen says "Windows protected your PC"

The executable is not code-signed. Click **More info → Run anyway**, or build it
yourself from source. Every release lists the SHA-256 of the uploaded
`dupefind.exe`; check it with:

```powershell
Get-FileHash .\dupefind.exe -Algorithm SHA256
```

### Antivirus flags the download

Small, unsigned, self-contained executables are sometimes flagged heuristically.
The full source is in this repository; building it locally produces the same
program. When in doubt, scan the file on VirusTotal and compare the hash with the
release notes.

### "VCRUNTIME140.dll was not found"

Release binaries link the C runtime statically — the only DLL dependency is
`KERNEL32.dll` — so the Visual C++ redistributable is not required. If you see
this message, you are using a very old or third-party build; download the latest
release.

### "This app can't run on your PC"

The release binary is 64-bit Windows (x64). It runs on Windows 10 and 11; 32-bit
Windows is not supported.

## Limitations

- Hard links are reported as duplicates. Deleting one link is safe but does not
  free space until the last link is gone.
- Sizes are logical file sizes; NTFS compression, sparse files, and cloud
  placeholders are not accounted for separately.
- One scan covers one root. Pass a parent folder (or run it twice) for multiple
  drives.
- No Recycle Bin integration; use `--quarantine` for reversible cleanup.
- Long paths work when the Windows long-path policy is enabled (the default on
  current Windows 11 builds).

## License

[MIT](LICENSE) © 2026 HıX5eT
