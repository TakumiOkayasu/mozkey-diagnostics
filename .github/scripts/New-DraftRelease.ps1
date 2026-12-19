#Requires -Version 7.4
param(
  [Parameter(Mandatory)][ValidatePattern('\Av[0-9]+\.[0-9]+\.[0-9]+\z', Options='None')][string] $Tag,
  [Parameter(Mandatory)][ValidatePattern('\A[0-9a-f]{64}\z')][string] $Target,
  [Parameter(Mandatory)][long] $Run,
  [Parameter(Mandatory)][string] $Repository,
  [Parameter(Mandatory)][ValidatePattern('\A[0-9a-f]{64}\z')][string] $Digest,
  [Parameter(Mandatory)][string] $Destination
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

# Also check drafts that have no Git tag yet. Never edit an existing release.
$tags = @(gh api "repos/$Repository/git/matching-refs/tags/$Tag" --jq '.[].ref')
if ($LASTEXITCODE -or "refs/tags/$Tag" -in $tags) { throw 'Cannot confirm an unused tag.' }
$releases = @(gh api "repos/$Repository/releases" --paginate --jq '.[].tag_name')
if ($LASTEXITCODE -or $Tag -in $releases) { throw 'Cannot confirm an unused release.' }

if (Get-ChildItem -LiteralPath $Destination -Force) { throw 'Use an empty staging directory.' }
gh run download $Run --repo $Repository --name MozkeyDiagnostics-x64 --dir $Destination
$files = @(Get-ChildItem -LiteralPath $Destination -Force)
if ($LASTEXITCODE -or $files.Count -ne 1 -or $files[0].Name -cne 'MozkeyDiagnostics.exe' -or
    $files[0].PSIsContainer -or $files[0].LinkType -or !$files[0].Length) { throw 'Unexpected artifact.' }
$exe = $files[0].FullName
$actual = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant()
if ($actual -ne $Digest) { throw 'The artifact differs from the tested executable.' }
$checksum = Join-Path $Destination 'SHA256SUMS'
"$actual  MozkeyDiagnostics.exe" | Set-Content -LiteralPath $checksum -Encoding ascii

gh release create $Tag $exe $checksum --draft --repo $Repository --target $Target --title "Mozkey Diagnostics $Tag" `
  --notes "Windows x64. Build $Target. Manual diagnostics require PowerShell 7.5+ (x64)."
if ($LASTEXITCODE) { throw 'Failed to create the draft. Check Releases before retrying.' }
