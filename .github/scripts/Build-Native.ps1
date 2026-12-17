$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Initialize-Msvc.ps1"
.\Build-NativeHelpers.ps1
.\resident\Build.ps1
