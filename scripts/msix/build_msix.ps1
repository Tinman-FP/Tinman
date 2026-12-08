<#
Builds the unsigned MSIX Store package from an existing install tree.
The package is intentionally NOT signed: the Microsoft Store strips and
re-signs uploads with Microsoft's certificate. For local installs use
Developer Mode loose-layout registration instead:
  ./scripts/msix/build_msix.ps1 -StageOnly
  Add-AppxPackage -Register <staging>\AppxManifest.xml
Requires the Windows SDK (makeappx.exe) unless -StageOnly is used.

The Store identity (IdentityName, Publisher, PublisherDisplayName) comes from
Partner Center's Product identity page; CI passes it from the repository
variables ORCA_MSIX_IDENTITY_NAME, ORCA_MSIX_PUBLISHER and
ORCA_MSIX_PUBLISHER_DISPLAY_NAME. Values left empty get sideload-only
placeholders, which Partner Center rejects.
#>
param(
    [string]$InstallDir = "build/OrcaSlicer",
    [string]$OutputPath = "build/Tinman_Windows_MSIX.msix",
    [ValidateSet("x64", "arm64")]
    [string]$Architecture = "x64",
    [string]$StagingDir = "",
    [switch]$StageOnly,
    [string]$IdentityName = "",
    [string]$Publisher = "",
    [string]$PublisherDisplayName = "",
    # Defaults to TINMANX1_PACKAGE_VERSION from version.inc.
    [string]$PackageVersion = "",
    # Print the MSIX version and exit without packaging.
    [switch]$PrintVersion
)
$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent

# Tinman's package version is YEAR.MONTH.DAY.PREVIEW (e.g. 2026.10.22.6). The MSIX
# version is YEAR.MMDD.PREVIEW.0 (2026.1022.6.0, i.e. TINMAN_MACOS_BUILD plus .0):
# every component stays within 65535, the fourth is 0 as the Store requires, and a
# later date, or a later preview of the same date, always gives a higher version.
function ConvertTo-MsixVersion([string]$Version) {
    if ($Version -notmatch '^(\d{1,5})\.(\d{1,2})\.(\d{1,2})\.(\d{1,5})$') {
        throw "Package version '$Version' is not YEAR.MONTH.DAY.PREVIEW"
    }
    $year, $month, $day, $preview = [int]$Matches[1], [int]$Matches[2], [int]$Matches[3], [int]$Matches[4]
    if ($year -gt 65535 -or $month -lt 1 -or $month -gt 12 -or $day -lt 1 -or $day -gt 31 -or $preview -gt 65535) {
        throw "Package version '$Version' does not fit the MSIX version scheme"
    }
    return "$year.$($month * 100 + $day).$preview.0"
}

if ([string]::IsNullOrEmpty($PackageVersion)) {
    $versionContent = Get-Content (Join-Path $repoRoot 'version.inc') -Raw
    if ($versionContent -notmatch 'set\(TINMANX1_PACKAGE_VERSION "([^"]+)"\)') {
        throw "Could not parse TINMANX1_PACKAGE_VERSION from version.inc"
    }
    $PackageVersion = $Matches[1]
}
$msixVersion = ConvertTo-MsixVersion $PackageVersion
if ($PrintVersion) {
    Write-Output $msixVersion
    return
}
Write-Output "MSIX version: $msixVersion (package version $PackageVersion)"

# Never fall back to another publisher's Store identity: without Tinman's Partner
# Center values the package gets placeholders and is a sideload/test package only.
$placeholders = [ordered]@{
    ORCA_MSIX_IDENTITY_NAME          = @('IdentityName', 'Tinman.SideloadTest')
    ORCA_MSIX_PUBLISHER              = @('Publisher', 'CN=Tinman Sideload Test')
    ORCA_MSIX_PUBLISHER_DISPLAY_NAME = @('PublisherDisplayName', 'Tinman (sideload test)')
}
$missing = @()
foreach ($variable in $placeholders.Keys) {
    $param, $placeholder = $placeholders[$variable]
    if ([string]::IsNullOrWhiteSpace((Get-Variable -Name $param -ValueOnly))) {
        Set-Variable -Name $param -Value $placeholder
        $missing += $variable
    }
}
$identitySummary = if ($missing.Count -eq 0) {
    'configured Store identity'
} elseif ($missing.Count -eq $placeholders.Count) {
    'placeholder identity (sideload/test only; Partner Center will reject this package)'
} else {
    Write-Warning "MSIX: Store identity is incomplete, missing $($missing -join ', ')"
    "incomplete Store identity, placeholders for $($missing -join ', ') (Partner Center will reject this package)"
}
Write-Output "MSIX identity: $identitySummary"
Write-Output "  Name=$IdentityName; Publisher=$Publisher; PublisherDisplayName=$PublisherDisplayName"

if (-not (Test-Path (Join-Path $InstallDir 'Tinman.exe'))) {
    throw "Tinman.exe not found in '$InstallDir' - build the install tree first"
}

if ([string]::IsNullOrEmpty($StagingDir)) {
    $StagingDir = Join-Path ([System.IO.Path]::GetTempPath()) 'tinman-msix-staging'
}
if (Test-Path $StagingDir) { Remove-Item $StagingDir -Recurse -Force }
New-Item -ItemType Directory -Force $StagingDir | Out-Null

Copy-Item -Path (Join-Path $InstallDir '*') -Destination $StagingDir -Recurse
Copy-Item -Path (Join-Path $PSScriptRoot 'assets') -Destination (Join-Path $StagingDir 'Assets') -Recurse

$manifest = Get-Content (Join-Path $PSScriptRoot 'AppxManifest.xml') -Raw
$manifest = $manifest.Replace('@MSIX_VERSION@', $msixVersion)
# Partner Center values may contain XML special characters (e.g. & in a display name).
$manifest = $manifest.Replace('@MSIX_IDENTITY_NAME@', [System.Security.SecurityElement]::Escape($IdentityName))
$manifest = $manifest.Replace('@MSIX_PUBLISHER@', [System.Security.SecurityElement]::Escape($Publisher))
$manifest = $manifest.Replace('@MSIX_PUBLISHER_DISPLAY_NAME@', [System.Security.SecurityElement]::Escape($PublisherDisplayName))
$manifest = $manifest.Replace('@MSIX_ARCH@', $Architecture)
Set-Content -Path (Join-Path $StagingDir 'AppxManifest.xml') -Value $manifest -Encoding utf8

if ($StageOnly) {
    Write-Output "Staged loose layout at: $StagingDir"
    return
}

# makeappx is a host tool: x64 runners ship only x64, arm64 runners ship arm64.
# Pick the build host's architecture (not the target $Architecture, which only
# affects the manifest ProcessorArchitecture above).
$hostArch = switch ($env:PROCESSOR_ARCHITECTURE) { 'ARM64' { 'arm64' } 'x86' { 'x86' } default { 'x64' } }
$makeappx = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\10.*\$hostArch\makeappx.exe" -ErrorAction SilentlyContinue |
    Sort-Object { [version]$_.Directory.Parent.Name } -Descending |
    Select-Object -First 1 -ExpandProperty FullName
if (-not $makeappx) {
    throw "makeappx.exe not found under '${env:ProgramFiles(x86)}\Windows Kits\10\bin\10.*\$hostArch' - install the Windows SDK"
}
Write-Output "Using makeappx: $makeappx"

& $makeappx pack /d $StagingDir /p $OutputPath /o
if ($LASTEXITCODE -ne 0) { throw "makeappx pack failed with exit code $LASTEXITCODE" }
Write-Output "Packed: $OutputPath"

if ($env:GITHUB_STEP_SUMMARY) {
    @(
        "### MSIX package ($Architecture)",
        "- Version: ``$msixVersion`` (package version ``$PackageVersion``)",
        "- Identity: $identitySummary",
        "- Name ``$IdentityName``, Publisher ``$Publisher``, PublisherDisplayName ``$PublisherDisplayName``",
        ''
    ) | Add-Content -Path $env:GITHUB_STEP_SUMMARY -Encoding utf8
}
