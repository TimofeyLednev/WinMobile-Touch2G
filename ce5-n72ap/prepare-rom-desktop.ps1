[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$WinceRoot,
    [string]$TouchFirmware,
    [string]$TouchCalibration,
    [ValidateRange(1, 2147483647)]
    [int]$DisplayDpi = 160,
    [string]$OutputDirectory,
    [switch]$Portrait,
    [string]$NlsFile
)

$ErrorActionPreference = 'Stop'
$kit = (Resolve-Path -LiteralPath $WinceRoot).ProviderPath
$sdk = Join-Path $kit 'SDK\BIN\I386'
$armTools = Join-Path $sdk 'ARM'
$sysgen = Join-Path $kit 'PUBLIC\CEBASE\CESYSGEN'
$target = Join-Path $sysgen 'OAK\TARGET\ARMV4I\RETAIL'
$runtimeLibrary = Join-Path $sysgen 'SDK\LIB\ARMV4I\RETAIL\coredll.lib'
$startupLibrary = Join-Path $sysgen 'SDK\LIB\ARMV4I\RETAIL\corelibc.lib'
$gpe = Join-Path $sysgen 'OAK\LIB\ARMV4I\RETAIL\gpe.lib'
$compiler = Join-Path $armTools 'cl.exe'
$linker = Join-Path $sdk 'link.exe'
$regcomp = Join-Path $kit 'PUBLIC\COMMON\OAK\BIN\I386\regcomp.exe'
$kernel = Join-Path $PSScriptRoot 'build\kern.exe'
$kernelMap = Join-Path $PSScriptRoot 'build\kern.map'
$driverSource = Join-Path $PSScriptRoot 'display.cpp'
$driverExports = Join-Path $PSScriptRoot 'display.def'
$registry = Join-Path $PSScriptRoot 'desktop.reg'
$output = Join-Path $PSScriptRoot 'build\rom-desktop'

$modules = @(
    'coredll.dll', 'filesys.exe', 'device.exe', 'devmgr.dll', 'pm.dll', 'busenum.dll',
    'ceddk.dll', 'gwes.exe', 'explorer.exe', 'ole32.dll', 'oleaut32.dll', 'commctrl.dll',
    'ceshell.dll', 'shcore.dll', 'ieceext.dll'
)
$moduleSources = $modules | ForEach-Object { Join-Path $target $_ }
$files = [ordered]@{
    'tahoma.ttf' = Join-Path $kit 'PUBLIC\COMMON\OAK\FILES\tahoma_1_07.ttf'
    'wince.nls' = Join-Path $kit 'release\wince.nls'
}
if ($NlsFile) {
    $files['wince.nls'] = (Resolve-Path -LiteralPath $NlsFile).ProviderPath
}
$includeTouch = $TouchFirmware -or $TouchCalibration
if ($includeTouch) {
    if (-not $TouchFirmware -or -not $TouchCalibration) {
        throw 'The touchscreen image needs both -TouchFirmware and -TouchCalibration.'
    }
    $output = Join-Path $PSScriptRoot 'build\rom-touch'
    $touchDirectory = Join-Path $PSScriptRoot 'touch'
    $touchSources = @('touch.c', 'spi.c', 'zephyr2.c') | ForEach-Object { Join-Path $touchDirectory $_ }
    $touchExports = Join-Path $touchDirectory 'touch.def'
    $files['z2-n72.bin'] = (Resolve-Path -LiteralPath $TouchFirmware).ProviderPath
    $files['z2-n72-cal.bin'] = (Resolve-Path -LiteralPath $TouchCalibration).ProviderPath
    foreach ($file in @('z2-n72.bin', 'z2-n72-cal.bin')) {
        $size = (Get-Item -LiteralPath $files[$file]).Length
        if ($size -lt 1 -or $size -gt 65535) {
            throw "Invalid size for $file ($size bytes)."
        }
    }
}
if ($Portrait) {
    $output += '-portrait'
}
if ($OutputDirectory) {
    $output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
}

$inputs = @(
    $compiler, $linker, $regcomp, $kernel, $kernelMap, $gpe, $runtimeLibrary, $startupLibrary,
    $driverSource, $driverExports, $registry
) + $moduleSources + @($files.Values)
if ($includeTouch) {
    $inputs += $touchSources + @($touchExports)
}
foreach ($path in $inputs) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "Missing desktop ROM input $path. Check the ARMV4I Sysgen output and kernel build."
    }
}

New-Item -ItemType Directory -Path $output -Force | Out-Null
$object = Join-Path $output 'n72disp.obj'
$driver = Join-Path $output 'n72disp.dll'
$driverMap = Join-Path $output 'n72disp.map'
$compileArgs = @(
    '/nologo', '/c', '/O2', '/W3', '/WX', '/Zl',
    '/QRarch4T', '/QRinterwork-return', '/QRimplicit-import-',
    '/D_ARM_', '/D_ARMV4I_', '/DARM', '/DWINCE', '/D_WIN32_WCE=0x500', '/DUNDER_CE=500',
    '/DUNICODE', '/D_UNICODE', "/DN72_DISPLAY_DPI=$DisplayDpi", "/I$kit\PUBLIC\COMMON\SDK\INC",
    "/I$kit\PUBLIC\COMMON\OAK\INC"
)
if ($Portrait) {
    $compileArgs += '/DN72_PORTRAIT'
}
$linkArgs = @(
    '/nologo', '/dll', '/entry:_DllMainCRTStartup', '/machine:thumb', '/subsystem:windowsce,5.0',
    '/nodefaultlib', '/fixed:no', "/out:$driver", "/map:$driverMap", "/def:$driverExports",
    $object, $gpe, $startupLibrary, $runtimeLibrary
)
$previousPath = $env:PATH
try {
    $env:PATH = "$armTools;$sdk;$previousPath"
    & $compiler @compileArgs /TP /GR- /GX- "/Fo$object" $driverSource
    if ($LASTEXITCODE -ne 0) {
        throw "Display driver compilation failed with code $LASTEXITCODE."
    }
    & $linker @linkArgs
    if ($LASTEXITCODE -ne 0) {
        throw "Display driver link failed with code $LASTEXITCODE."
    }
    if ($includeTouch) {
        $touchObjects = foreach ($source in $touchSources) {
            $touchObject = Join-Path $output ([IO.Path]::GetFileNameWithoutExtension($source) + '.obj')
            & $compiler @compileArgs /TC "/Fo$touchObject" $source | Out-Host
            if ($LASTEXITCODE -ne 0) {
                throw "Touchscreen driver compilation failed with code $LASTEXITCODE."
            }
            $touchObject
        }
        $touchDll = Join-Path $output 'touch.dll'
        $touchMap = Join-Path $output 'touch.map'
        $touchLinkArgs = @(
            '/nologo', '/dll', '/entry:_DllMainCRTStartup', '/machine:thumb', '/subsystem:windowsce,5.0',
            '/nodefaultlib', '/fixed:no', "/out:$touchDll", "/map:$touchMap", "/def:$touchExports"
        ) + $touchObjects + @($startupLibrary, $runtimeLibrary)
        & $linker @touchLinkArgs
        if ($LASTEXITCODE -ne 0) {
            throw "Touchscreen driver link failed with code $LASTEXITCODE."
        }
    }
} finally {
    $env:PATH = $previousPath
}

& $regcomp $registry $output
if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath (Join-Path $output 'default.fdf') -PathType Leaf)) {
    throw "Registry compilation failed to produce default.fdf."
}
Copy-Item -LiteralPath (@($kernel, $kernelMap) + $moduleSources) -Destination $output
foreach ($name in $files.Keys) {
    Copy-Item -LiteralPath $files[$name] -Destination (Join-Path $output $name)
}

$manifest = Join-Path $output 'ce.bib'
$lines = @(
    if ($Portrait) { '; N72AP display: portrait' }
    Get-Content -LiteralPath (Join-Path $PSScriptRoot 'config.bib')
    '    FSRAMPERCENT=20202020'
    ''
    'MODULES'
    '    nk.exe       kern.exe     NK  SH'
    '    n72disp.dll  n72disp.dll  NK  SH'
    foreach ($name in $modules) { "    $name  $name  NK  SH" }
    if ($includeTouch) { '    touch.dll    touch.dll    NK  SH' }
    ''
    'FILES'
    '    default.fdf  default.fdf  NK  SH'
    foreach ($name in $files.Keys) { "    $name  $name  NK  SH" }
)
Set-Content -LiteralPath $manifest -Value $lines -Encoding Ascii
Get-Item -LiteralPath $manifest
