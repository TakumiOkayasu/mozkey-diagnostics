#Requires -Version 7.0
param([Parameter(Mandatory)][string] $MozkeyRoot)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$revision = '1e1e7e4d25a30110789b045b2261482610417873'
$source = (Resolve-Path -LiteralPath $MozkeyRoot).ProviderPath
$root = Split-Path $PSScriptRoot
$work = Join-Path ([IO.Path]::GetTempPath()) ('mozkey-focus-' + [guid]::NewGuid())
$tip = Join-Path $work 'src/win32/tip'
$files = 'tip_text_service.cc','tip_text_service.h','tip_keyevent_handler.cc','tip_edit_session.cc'

function Apply-Patch($Name) {
  $filters = @($files | ForEach-Object { "--include=src/win32/tip/$_" })
  git apply @filters -- (Join-Path $root $Name)
  if ($LASTEXITCODE) { throw "Cannot apply $Name" }
}

# Require exactly one lookup at the indicated call site in the pinned source.
function Get-Lookup($Code, $Signature) {
  $start = $Code.IndexOf($Signature, [StringComparison]::Ordinal)
  if ($start -lt 0) { throw "Missing $Signature" }
  $end = $Code.IndexOf("`n}", $start, [StringComparison]::Ordinal)
  $calls = [regex]::Matches($Code.Substring($start, $end - $start),
    'TipPrivateContext\* private_context =\s*text_service->(Get(?:OrCreate)?PrivateContext)\(context(?:\.get\(\))?\);')
  if ($calls.Count -ne 1) { throw "Ambiguous context lookup in $Signature" }
  return $calls[0].Groups[1].Value
}

function Test-Variant([bool] $Recovery) {
  $service = Get-Content -LiteralPath "$tip/tip_text_service.cc" -Raw
  $keys = Get-Content -LiteralPath "$tip/tip_keyevent_handler.cc" -Raw
  $edit = Get-Content -LiteralPath "$tip/tip_edit_session.cc" -Raw
  $start = $service.IndexOf('  TipPrivateContext* GetPrivateContext(ITfContext* context) override {', [StringComparison]::Ordinal)
  $end = $service.IndexOf('  TipThreadContext* GetThreadContext() override {', [StringComparison]::Ordinal)
  if ($start -lt 0 -or $end -le $start) { throw 'Cannot isolate context accessors.' }
  $testKey = Get-Lookup $keys 'HRESULT OnTestKey('
  $key = Get-Lookup $keys 'HRESULT OnKey('
  $open = Get-Lookup $edit 'bool TipEditSession::SwitchInputModeAsync('
  @(
    $service.Substring($start, $end - $start).Replace(' override {', ' {')
    "TipPrivateContext* TestKey(ITfContext* c) { return $testKey(c); }"
    "TipPrivateContext* Key(ITfContext* c) { return $key(c); }"
    "TipPrivateContext* Open(ITfContext* c) { return $open(c); }"
    "static constexpr bool kRecovery = $([int]$Recovery);"
  ) | Set-Content -LiteralPath lookup.inc -Encoding utf8
  $fixture = Join-Path $PSScriptRoot 'fixtures/FocusRecovery.cpp'
  if ($IsWindows) {
    cl.exe /nologo /std:c++23 /EHsc /utf-8 /I. /Fe:probe.exe $fixture
  } else {
    c++ -std=c++23 -I. -o probe.exe $fixture
  }
  if ($LASTEXITCODE) { throw 'Cannot compile focus control.' }
  & ./probe.exe
  if ($LASTEXITCODE) { throw "Unexpected context result, recovery=$Recovery." }
  Write-Host "PASS context lookup for OnTestKey, OnKey and SwitchInputModeAsync, recovery=$Recovery"
}

[void][IO.Directory]::CreateDirectory($tip)
Push-Location $work
try {
  foreach ($file in $files) {
    git -C $source show "${revision}:src/win32/tip/$file" > "$tip/$file"
    if ($LASTEXITCODE) { throw "Missing pinned file $file" }
  }
  Apply-Patch 'Mozkey-v1.4.0-diagnostics.patch'
  Test-Variant $false
  Apply-Patch 'Mozkey-545-focus.patch'
  Test-Variant $true
} finally {
  Pop-Location
  Remove-Item -LiteralPath $work -Recurse -Force
}
