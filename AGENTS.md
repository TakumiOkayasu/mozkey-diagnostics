# Repository Guidelines

## Project Structure & Module Organization

- `Collect-MozkeyTrace.ps1` orchestrates captures, snapshots, and markers for Mozkey issue #472.
  `MozkeyTraceControl.cpp` manages Event Tracing for Windows (ETW) sessions.
  `Decode-MozkeyTrace.cpp` converts ETL traces to CSV and contains the decoder self-tests.
  Both native helpers ship as `.exe` files in the repository root.
- `Mozkey-v1.1.0-diagnostics.patch` instruments the upstream Mozkey text input processor.
  `diagnostic-tip/` contains the x86 and x64 diagnostic DLLs.`captures/` holds local capture output.
  See `README.md` for the Japanese capture and analysis instructions.

## Build, Test, and Development Commands

From an x64 Visual Studio Developer Command Prompt,
build the native helpers with the Windows SDK:

```bat
cl /nologo /std:c++23 /utf-8 /EHsc Decode-MozkeyTrace.cpp advapi32.lib
cl /nologo /std:c++23 /utf-8 /EHsc MozkeyTraceControl.cpp advapi32.lib
```

Start a 20-minute recording with

```powershell
powershell.exe -NoProfile -File .\Collect-MozkeyTrace.ps1 -Action Record -Minutes 20
```

Use an elevated shell for ETW or add `-SnapshotsOnly` for a snapshot-only run.
Pass `Mark`, `Stop`, or `Status` to `-Action` in a second shell.

To rebuild the diagnostic installer, use a separate Mozkey v1.1.0 checkout.
Run `git apply --check` with the diagnostics patch,
then follow the dependency and Bazel build steps in `README.md`.

## Coding Style & Naming Conventions

Follow `.editorconfig` for tabs in `.cpp`, two-space indentation elsewhere, UTF-8, CRLF for PowerShell, and LF elsewhere.
Match existing PowerShell `Verb-Noun` helpers such as `Get-CurrentCapture`, C++ `PascalCase` functions such as `ReadMozkeyPayload`, and `k`-prefixed constants.

## Testing Guidelines

Run `.\Decode-MozkeyTrace.exe --self-test` for payload parsing,
Windows event allowlists, and UTC timestamps.
Add decoder regression cases to `SelfTest()` in `Decode-MozkeyTrace.cpp`.
For capture changes, use empty text fields to compare Alt+backtick and both IME icon clicks before lock and after unlock,
then repeat in Notepad. Check `marks-*.json` and, for ETW runs, `events.csv`.

Run:

```powershell
powershell.exe -NoProfile -File .\tests\Test-CollectMozkeyTrace.ps1
```

for capture and recovery tests with a fake ETW controller.

## Commit & Pull Request Guidelines

Git history contains only `first commit`. Use a short imperative subject.
In pull requests, summarize diagnostic changes, link Mozkey issue #472 when relevant, and report the checks you ran.
Keep raw captures local and preserve metadata-only logging and secure-input suppression.
