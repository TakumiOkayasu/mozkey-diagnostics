# Repository Guidelines

## Project Structure & Module Organization

- `Collect-MozkeyTrace.ps1` records captures, snapshots, and markers.
  It loads the C# snapshot queries and hotkey listener from `interop/`.
- `MozkeyTraceControl.cpp` manages Event Tracing for Windows (ETW) sessions.
- `Decode-MozkeyTrace.cpp` converts ETL to CSV and contains decoder self-tests.
- `Invoke-Mozkey472Emulation.ps1` runs the isolated test with
  `Mozkey472Emulation.cpp`. `Build-NativeHelpers.ps1` generates the three `.exe`
  files and `native-build.json` in the repository root. Generated outputs are
  ignored by Git and shipped through the `Native helpers` workflow artifact.
  WinAPI implementations and their C++ contracts are in `interop/`.
- `Mozkey-v1.4.0-diagnostics.patch` instruments the upstream input processor.
  `diagnostic-tip/` contains older DLLs for isolated tests only. `captures/` holds
  local logs. See `README.md` for Japanese instructions.

## Build, Test, and Development Commands

From an x64 Visual Studio Developer PowerShell with PowerShell 7 or later,
build the native helpers with the Windows SDK:

```powershell
pwsh -NoProfile -File .\Build-NativeHelpers.ps1
```

The script retains the existing C++23 compiler and linker options, builds into
a temporary directory, and runs the new decoder's self-test before publishing.
It records SHA-256 hashes of the native sources, headers, build script, and EXEs.
Run `pwsh -NoProfile -File .\Build-NativeHelpers.ps1 -VerifyOnly` to check an
extracted artifact without a compiler. Keep the sources in that artifact.
Do not hand-edit the generated manifest or commit native helper EXEs.

Capture startup, decoding, and isolated emulation verify their required EXEs.
ETW shutdown remains available without a matching build so an interrupted or
older capture can still be stopped. Snapshot-only commands need no native build.

clangd reads the C++ standard from `compile_flags.txt`. `mise.toml` selects
LLVM for environments that use mise.

For C# checks, run `mise install dotnet` once. From the repository root, run:

```powershell
mise exec dotnet -- dotnet build interop/Interop.Analysis.csproj
mise exec dotnet -- dotnet format whitespace interop --folder --exclude bin obj --verify-no-changes
```

Omit `--verify-no-changes` to apply whitespace fixes. Open the repository in
Zed with the C# extension and the mise SDK on `PATH` for Roslyn diagnostics.
The analysis project targets C# 8.0 and .NET Standard 2.1 for the PowerShell
7.0 baseline. At runtime, `Add-Type -LiteralPath` loads each C# source separately.

Wait for symptoms on Windows with PowerShell 7 or later:

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Watch -SnapshotsOnly
```

Press Ctrl+Shift+F9 to record the foreground state and finish the capture.
For ETW, omit `-SnapshotsOnly` and start in an elevated shell.
Pass `Mark`, `Stop`, or `Status` to `-Action` in a second shell.

To rebuild the diagnostic installer, use a separate Mozkey v1.4.0 checkout.
Run `git apply --check` with the diagnostics patch,
then follow the MSI instructions in `DIAGNOSTICS.md`.
The `Native helpers` workflow checks patch applicability before building the EXEs.
The separate `Diagnostic TIP` workflow runs only for relevant PR changes or a
manual dispatch. Run `python -B tests/test_diagnostic_tip.py` for failure handling.
Use `python -B .github/scripts/verify_diagnostic_tip.py <checkout> --variant baseline`
and repeat with `--variant recovery` in another clean v1.4.0 checkout for #545.
Each invocation checks the pinned revision, applies its patches, and uses the
upstream dependency script and Bazel configuration to build the x64 TIP and run
`//win32/tip:tip_input_mode_manager_test`. It skips Qt, WiX, dictionary generation,
packaging and TIP registration. Discard patched checkouts even on failure.
Only the subsequent baseline bundle step and the separate MSI workflow still
use PowerShell for these builds. See `DIAGNOSTICS.md` for local commands.

## Coding Style & Naming Conventions

Follow `.editorconfig`. C++ uses tabs with a width of four. The default is
two-space indentation, UTF-8, and LF.
PowerShell uses UTF-8 with a BOM and CRLF.
Use PowerShell `Verb-Noun` names, C++ `PascalCase` function names, and
`k`-prefixed C++ constants.

Put C# comments on separate lines.

Always brace C++ `if`, `for`, and `while` bodies. Name compound conditions
for what they check. Prefer brace initialization with a space before the
opening brace and use C++23 standard library features where they simplify code.
Keep WinAPI calls behind contracts that use no Windows SDK types.

## Testing Guidelines

Run `.\Decode-MozkeyTrace.exe --self-test` for payload parsing,
Windows event allowlists, and UTC timestamps.
Add decoder regression cases to `SelfTest()` in `Decode-MozkeyTrace.cpp`.
For Watch changes, press Ctrl+Shift+F9 in the affected window and check
`marks-*.json` and, for ETW runs, `events.csv`. For the before-and-after
comparison, use the same empty text field before lock and after unlock.
Check Alt+backtick, both IME button clicks, and hover. Repeat in Notepad
after the first capture.

Run:

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\tests\Test-NativeHelpers.ps1
pwsh -NoProfile -ExecutionPolicy Bypass -File .\tests\Test-DiagnosticTipBuild.ps1
pwsh -NoProfile -ExecutionPolicy Bypass -File .\tests\Test-CollectMozkeyTrace.ps1
pwsh -NoProfile -ExecutionPolicy Bypass -File .\tests\Test-Mozkey472Emulation.ps1
```

The capture tests use a fake ETW controller. Add `-NativeHotkeys` to
`Test-CollectMozkeyTrace.ps1` to test registration and release on the Windows desktop.
Use `-NativeTip` in an elevated shell with the patched v1.4.0 TIP installed
and an empty, non-sensitive input field ready to verify both ETW responses.

On Linux with a C++23 compiler (`c++`), run
`pwsh -NoProfile -File ./tests/Test-MozkeyHotkeyShutdown.ps1`
to exercise the Watch command through Win32 and ETW test fixtures.

## Commit & Pull Request Guidelines

Use a short imperative commit subject. In pull requests, summarize diagnostic
changes, link Mozkey issue #472 when relevant, and report the checks you ran.
Keep raw captures local and preserve metadata-only logging and secure-input
suppression.
