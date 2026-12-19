#Requires -Version 7.4
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$scriptPath = Join-Path $PSScriptRoot '../.github/scripts/New-DraftRelease.ps1'
$root = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
$sha = 'b' * 64
$tag = 'v1.2.3'
$repo = 'example/project'
$published = [Collections.Generic.List[object]]::new()

# Observe the exact publication request without a token or any network access.
function gh {
  $global:LASTEXITCODE = 0
  if ($args[0] -eq 'api') {
    if ($case -eq 'offline') { $global:LASTEXITCODE = 1 }
    if ($case -eq 'tag' -and $args[1] -like '*/git/matching-refs/*') { "refs/tags/$tag" }
    if ($case -eq 'draft' -and $args[1] -like '*/releases') { $tag }
  } elseif ($args[0] -eq 'run' -and $args[1] -eq 'download') {
    if ($args[2] -ne 123 -or $args -notcontains 'MozkeyDiagnostics-x64') { throw 'Wrong artifact.' }
    if ($case -ne 'missing') { [IO.File]::WriteAllText("$root/MozkeyDiagnostics.exe", 'tested') }
    if ($case -eq 'extra') { [IO.File]::WriteAllText("$root/other.exe", 'extra') }
  } elseif ($args[0] -eq 'release' -and $args[1] -eq 'create') {
    $published.Add($args)
  } else { throw "Unexpected command: $args" }
}

try {
  $null = New-Item -ItemType Directory -Path $root
  $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes('tested')))
  foreach ($case in 'invalid','tag','draft','offline','missing','extra','hash','success') {
    $options = @{ Tag = $tag; Target = $sha; Run = 123; Repository = $repo; Digest = $hash; Destination = $root }
    if ($case -eq 'invalid') { $options.Tag = 'v1.2.3/branch' }
    if ($case -eq 'hash') { $options.Digest = '0' * 64 }
    $failure = $null
    try { & $scriptPath @options } catch { $failure = $_ }
    if ($case -ne 'success') {
      if (!$failure -or $published.Count) { throw "Unsafe draft for $case." }
    } else {
      if ($failure) { throw $failure }
      $request = $published[0]
      if ($published.Count -ne 1 -or $request -notcontains '--draft' -or $request[2] -ne $tag -or
          $request[$request.IndexOf('--target') + 1] -ne $sha -or $request -notcontains (Join-Path $root 'MozkeyDiagnostics.exe') -or
          $request -notcontains (Join-Path $root 'SHA256SUMS') -or (Get-Content "$root/SHA256SUMS") -cne "$($hash.ToLowerInvariant())  MozkeyDiagnostics.exe") {
        throw 'Did not stage the tested executable and checksum as a draft.'
      }
    }
    Get-ChildItem -LiteralPath $root | Remove-Item -Force
    Write-Host "PASS $case"
  }
} finally {
  Remove-Item -LiteralPath $root -Recurse -Force
}
