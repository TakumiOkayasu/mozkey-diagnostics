param([Parameter(Mandatory)][string] $Events)
$ErrorActionPreference = 'Stop'

# Only use files from this invocation. Platform transitions can change bazel-bin.
$paths = foreach ($line in [IO.File]::ReadLines($Events)) {
  if (!$line.Contains('mozc_tip64.dll')) { continue }
  $event = ConvertFrom-Json -InputObject $line -AsHashtable
  foreach ($file in $event.namedSetOfFiles.files) {
    if (!$file.uri) { continue }
    $uri = [uri]$file.uri
    if (!$uri.IsFile -or $uri.AbsolutePath -notlike '*/win32/tip/mozc_tip64.dll') { continue }
    if ([IO.File]::Exists($uri.LocalPath)) { $uri.LocalPath }
  }
}
$candidates = @($paths | Sort-Object -Unique)
if ($candidates.Count -ne 1) { throw "Expected one tested x64 TIP, found $($candidates.Count)." }
$candidates[0]
