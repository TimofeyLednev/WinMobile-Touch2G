[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$WinceRoot
)

$ErrorActionPreference = 'Stop'
$kit = (Resolve-Path -LiteralPath $WinceRoot).ProviderPath
$tools = Join-Path $kit 'SDK\BIN\I386'
$armTools = Join-Path $tools 'ARM'
$ceLibraries = Join-Path $kit 'PUBLIC\COMMON\OAK\LIB\ARMV4I\RETAIL'
$oalLibraries = Join-Path $kit 'PLATFORM\COMMON\LIB\ARMV4I\RETAIL'
$kernelLibrary = Join-Path $kit 'PUBLIC\CEBASE\CESYSGEN\OAK\LIB\ARMV4I\RETAIL\nk.lib'
$outputDir = Join-Path $PSScriptRoot 'build'
$kernel = Join-Path $outputDir 'kern.exe'
$map = Join-Path $outputDir 'kern.map'
$pdb = Join-Path $outputDir 'kern.pdb'

function Invoke-CeTool([string]$Tool, [string[]]$Arguments) {
    & $Tool @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$(Split-Path -Leaf $Tool) exited with code $LASTEXITCODE."
    }
}

if (-not (Test-Path -LiteralPath $kernelLibrary -PathType Leaf)) {
    throw "ARMV4I nk.lib is missing. Run CEBASE Sysgen for an ARMV4I retail build first."
}

$previousPath = $env:PATH
try {
    $env:PATH = "$armTools;$tools;$previousPath"
    & (Join-Path $PSScriptRoot 'build-startup.ps1') -WinceRoot $kit | Out-Null

    $cpuObject = Join-Path $outputDir 'cpu.obj'
    Invoke-CeTool (Join-Path $armTools 'armasm.exe') @(
        '-32', '-arch', '4T', '-o', $cpuObject, (Join-Path $PSScriptRoot 'cpu.s')
    )

    $objects = @((Join-Path $outputDir 'startup.obj'), $cpuObject)
    $rtcFileTime = [DateTime]::SpecifyKind((Get-Date), [DateTimeKind]::Utc).ToFileTimeUtc()
    $cOptions = @(
        "/DN72_BOOT_FILETIME=${rtcFileTime}ui64",
        '/nologo', '/c', '/TC', '/O2', '/W3', '/WX', '/Zl', '/QRarch4T', '/QRinterwork-return', '/QRimplicit-import-',
        '/D_ARM_', '/D_ARMV4I_', '/DARM', '/DWINCE', '/D_WIN32_WCE=0x500', '/DUNDER_CE=500',
        "/I$kit\PUBLIC\COMMON\SDK\INC", "/I$kit\PUBLIC\COMMON\OAK\INC", "/I$kit\PUBLIC\COMMON\DDK\INC",
        "/I$kit\PLATFORM\COMMON\SRC\INC"
    )
    foreach ($name in @('board', 'debug', 'timer')) {
        $object = Join-Path $outputDir "$name.obj"
        Invoke-CeTool (Join-Path $armTools 'cl.exe') ($cOptions + @(
            "/Fo$object", (Join-Path $PSScriptRoot "$name.c")
        ))
        $objects += $object
    }

    $commonLibraries = @(
        'oal_cache_arm.lib', 'oal_cache.lib', 'oal_memory_arm.lib',
        'oal_intr.lib', 'oal_intr_common.lib', 'oal_power_stub.lib',
        'oal_timer_idle_stub.lib', 'oal_ioctl.lib', 'oal_io.lib', 'oal_other.lib', 'oal_log.lib'
    ) | ForEach-Object { Join-Path $oalLibraries $_ }
    $linkOptions = @(
        '/nologo', '/machine:thumb', '/entry:StartUp', '/nodefaultlib', '/subsystem:windowsce,5.0',
        '/debug', '/fixed:no', "/out:$kernel", "/map:$map", "/pdb:$pdb"
    )
    Invoke-CeTool (Join-Path $tools 'link.exe') (
        $linkOptions + $objects + @($kernelLibrary) + $commonLibraries + @(Join-Path $ceLibraries 'fulllibc.lib')
    )
} finally {
    $env:PATH = $previousPath
}

Get-Item -LiteralPath $kernel
