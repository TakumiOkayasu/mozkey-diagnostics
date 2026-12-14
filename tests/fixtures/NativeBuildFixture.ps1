function Copy-NativeBuildFixture([string] $SourceRoot, [string] $Destination) {
  [void][IO.Directory]::CreateDirectory((Join-Path $Destination 'interop'))
  $inputs = @(
    'Decode-MozkeyTrace.cpp', 'MozkeyTraceControl.cpp', 'Mozkey472Emulation.cpp', 'PrintLine.hpp',
    'interop/EtwTraceReader.cpp', 'interop/EtwTraceReader.hpp',
    'interop/EtwTraceSession.cpp', 'interop/EtwTraceSession.hpp',
    'interop/TsfEmulation.cpp', 'interop/TsfEmulation.hpp',
    'interop/EtwEventCatalog.hpp', 'interop/EtwProviderIds.hpp', 'Build-NativeHelpers.ps1'
  )
  foreach ($relativePath in $inputs) {
    Copy-Item -LiteralPath (Join-Path $SourceRoot $relativePath) -Destination (Join-Path $Destination $relativePath)
  }
  foreach ($name in 'Decode-MozkeyTrace', 'MozkeyTraceControl', 'Mozkey472Emulation') {
    [IO.File]::WriteAllText((Join-Path $Destination "$name.exe"), "fixture $name")
  }
  Write-NativeBuildFixtureManifest $Destination
}

# Construct the fixture independently of the production manifest writer.
function Write-NativeBuildFixtureManifest([string] $Root) {
  $sources = @{}
  foreach ($file in (Get-ChildItem -LiteralPath $Root -Recurse -File)) {
    if ($file.Extension -notin '.cpp', '.hpp' -and $file.Name -ne 'Build-NativeHelpers.ps1') { continue }
    $relative = [IO.Path]::GetRelativePath($Root, $file.FullName).Replace('\', '/')
    $sources[$relative] = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash
  }
  $binaries = @{}
  foreach ($name in 'Decode-MozkeyTrace', 'MozkeyTraceControl', 'Mozkey472Emulation') {
    $binaries["$name.exe"] = (Get-FileHash -LiteralPath (Join-Path $Root "$name.exe") -Algorithm SHA256).Hash
  }
  @{ SchemaVersion = 1; Sources = $sources; Binaries = $binaries } |
    ConvertTo-Json -Depth 3 | Set-Content -LiteralPath (Join-Path $Root 'native-build.json') -Encoding utf8
}
