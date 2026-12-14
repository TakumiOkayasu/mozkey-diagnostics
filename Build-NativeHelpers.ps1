#Requires -Version 7.0

[CmdletBinding(DefaultParameterSetName = 'Build')]
param(
  [Parameter(Mandatory, ParameterSetName = 'Verify')]
  [switch] $VerifyOnly,

  [Parameter(ParameterSetName = 'Verify')]
  [ValidateNotNullOrEmpty()]
  [ValidateSet('Decode-MozkeyTrace', 'MozkeyTraceControl', 'Mozkey472Emulation')]
  [string[]] $Name = @('Decode-MozkeyTrace', 'MozkeyTraceControl', 'Mozkey472Emulation')
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Get-NativeSourceHashes([string] $Root) {
  $paths = @('Build-NativeHelpers.ps1')
  foreach ($directory in @($Root, (Join-Path $Root 'interop'))) {
    $paths += Get-ChildItem -LiteralPath $directory -File -Recurse:($directory -ne $Root) |
      Where-Object Extension -in '.cpp', '.hpp' |
      ForEach-Object { [IO.Path]::GetRelativePath($Root, $_.FullName).Replace('\', '/') }
  }
  $hashes = [ordered]@{}
  foreach ($path in ($paths | Sort-Object)) {
    $hashes[$path] = (Get-FileHash -LiteralPath (Join-Path $Root $path) -Algorithm SHA256).Hash
  }
  return $hashes
}

function Test-NativeHashMatch($Expected, $Actual) {
  if ($Actual -isnot [Collections.IDictionary] -or $Actual.Count -ne $Expected.Count) { return $false }
  foreach ($key in $Expected.Keys) {
    if (-not $Actual.Contains($key) -or $Actual[$key] -isnot [string] -or $Actual[$key] -cne $Expected[$key]) { return $false }
  }
  return $true
}

function Assert-NativeHelperBuild([string] $Root, [string[]] $Name) {
  try {
    $manifest = Get-Content -LiteralPath (Join-Path $Root 'native-build.json') -Raw | ConvertFrom-Json -AsHashtable
    $version = $manifest.SchemaVersion
    if (($version -isnot [int] -and $version -isnot [long]) -or $version -ne 1) {
      throw 'native-build.json の形式に対応していません。'
    }
    $expectedNames = @('Decode-MozkeyTrace.exe', 'MozkeyTraceControl.exe', 'Mozkey472Emulation.exe')
    if ($manifest.Binaries -isnot [Collections.IDictionary] -or $manifest.Binaries.Count -ne $expectedNames.Count) {
      throw 'native-build.json に3件の EXE の検証情報がありません。'
    }
    foreach ($file in $expectedNames) {
      if (-not $manifest.Binaries.Contains($file) -or $manifest.Binaries[$file] -isnot [string] -or
          $manifest.Binaries[$file] -cnotmatch '^[0-9A-F]{64}$') {
        throw "$file の検証情報が正しくありません。"
      }
    }
    if (-not (Test-NativeHashMatch (Get-NativeSourceHashes $Root) $manifest.Sources)) {
      throw 'ソースまたはビルド手順がビルド時と一致しません。'
    }
    foreach ($tool in $Name) {
      $file = "$tool.exe"
      $hash = (Get-FileHash -LiteralPath (Join-Path $Root $file) -Algorithm SHA256).Hash
      if ($hash -cne $manifest.Binaries[$file]) { throw "$file がビルド時と一致しません。" }
    }
  } catch {
    throw "ネイティブツールを確認できません。x64 開発者 PowerShell で .\Build-NativeHelpers.ps1 を実行して再ビルドしてください。`n$($_.Exception.Message)"
  }
}

function Invoke-NativeBuildCommand([string] $Command, [string[]] $Arguments) {
  # Check native exit codes explicitly for the PowerShell 7.0 baseline.
  $PSNativeCommandUseErrorActionPreference = $false
  & $Command @Arguments | Out-Host
  if ($LASTEXITCODE -ne 0) { throw "$Command が失敗しました (終了コード $LASTEXITCODE)。" }
}

function Invoke-NativeBuild([string] $Root) {
  $sources = Get-NativeSourceHashes $Root
  $stage = Join-Path $Root ('.native-build-' + [Guid]::NewGuid().ToString('N'))
  [void][IO.Directory]::CreateDirectory($stage)
  Push-Location $Root
  try {
    $common = @('/nologo', '/std:c++23', '/utf-8', '/EHsc', "/Fo$stage/")
    Invoke-NativeBuildCommand 'cl.exe' ($common + @("/Fe$stage/Decode-MozkeyTrace.exe",
      'Decode-MozkeyTrace.cpp', 'interop/EtwTraceReader.cpp', 'advapi32.lib'))
    Invoke-NativeBuildCommand 'cl.exe' ($common + @("/Fe$stage/MozkeyTraceControl.exe",
      'MozkeyTraceControl.cpp', 'interop/EtwTraceSession.cpp', 'advapi32.lib'))
    Invoke-NativeBuildCommand 'cl.exe' ($common + @('/MT', '/W4', "/Fe$stage/Mozkey472Emulation.exe",
      'Mozkey472Emulation.cpp', 'interop/TsfEmulation.cpp', '/link',
      'ole32.lib', 'oleaut32.lib', 'user32.lib', 'uuid.lib', 'dbghelp.lib'))
    Invoke-NativeBuildCommand (Join-Path $stage 'Decode-MozkeyTrace.exe') @('--self-test')
    if (-not (Test-NativeHashMatch $sources (Get-NativeSourceHashes $Root))) {
      throw 'ビルド中にソースが変更されました。再ビルドしてください。'
    }
    $binaries = [ordered]@{}
    foreach ($file in 'Decode-MozkeyTrace.exe', 'MozkeyTraceControl.exe', 'Mozkey472Emulation.exe') {
      $binaries[$file] = (Get-FileHash -LiteralPath (Join-Path $stage $file) -Algorithm SHA256).Hash
    }
    $manifest = Join-Path $Root 'native-build.json'
    @{ SchemaVersion = 1; Sources = $sources; Binaries = $binaries } |
      ConvertTo-Json -Depth 3 | Set-Content -LiteralPath (Join-Path $stage 'native-build.json') -Encoding utf8

    # A failed compile leaves the previous bundle intact. A partial publish has no valid manifest.
    Remove-Item -LiteralPath $manifest -Force -ErrorAction SilentlyContinue
    foreach ($file in $binaries.Keys) {
      Move-Item -LiteralPath (Join-Path $stage $file) -Destination (Join-Path $Root $file) -Force
    }
    Move-Item -LiteralPath (Join-Path $stage 'native-build.json') -Destination $manifest
  } finally {
    Pop-Location
    Remove-Item -LiteralPath $stage -Recurse -Force
  }
}

if ($VerifyOnly) {
  Assert-NativeHelperBuild $PSScriptRoot $Name
} else {
  if (-not $IsWindows -or $env:VSCMD_ARG_TGT_ARCH -ne 'x64') {
    throw 'Visual Studio の x64 開発者 PowerShell から実行してください。'
  }
  Invoke-NativeBuild $PSScriptRoot
  Write-Host '3件の EXE をビルドし、デコーダーの自己テストを確認しました。'
}
