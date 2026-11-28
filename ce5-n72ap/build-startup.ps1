[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$WinceRoot
)

$ErrorActionPreference = 'Stop'
$kit = (Resolve-Path -LiteralPath $WinceRoot).ProviderPath
$tools = Join-Path $kit 'SDK\BIN\I386'
$armTools = Join-Path $tools 'ARM'
$assembler = Join-Path $armTools 'armasm.exe'
if (-not (Test-Path -LiteralPath $assembler -PathType Leaf)) {
    throw "The Platform Builder ARM assembler was not found at $assembler."
}

$outputDir = Join-Path $PSScriptRoot 'build'
New-Item -ItemType Directory -Path $outputDir -Force | Out-Null
$objectFile = Join-Path $outputDir 'startup.obj'
$previousPath = $env:PATH
try {
    $env:PATH = "$armTools;$tools;$previousPath"
    & $assembler '-32' '-arch' '4T' '-o' $objectFile (Join-Path $PSScriptRoot 'startup.s')
    if ($LASTEXITCODE -ne 0) {
        throw "armasm exited with code $LASTEXITCODE."
    }
} finally {
    $env:PATH = $previousPath
}

Get-Item -LiteralPath $objectFile
