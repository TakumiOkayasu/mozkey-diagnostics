param([Parameter(Mandatory)][string[]] $OutputLines)
$ErrorActionPreference = 'Stop'

# The upstream launcher also prints BAZEL_LLVM=... to stdout.
# The public target is mozc_tip64.dll, not the .dll.dll intermediate.
$candidates = @(foreach ($line in $OutputLines) {
  $dir = $line.Trim()
  if (![IO.Path]::IsPathFullyQualified($dir)) { continue }
  $file = [IO.Path]::Combine($dir, 'win32', 'tip', 'mozc_tip64.dll')
  if ([IO.File]::Exists($file)) { $file }
})
if ($candidates.Count -ne 1) { throw "Expected one tested x64 TIP, found $($candidates.Count)." }
$candidates[0]
