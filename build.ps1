[CmdletBinding()]
param(
    [string]$CreoRoot = 'C:\Program Files\PTC\Creo 2.0',
    [string]$VisualCpp,
    [string]$VisualCppHeaders,
    [string]$WindowsSdk,
    [string]$ToolRoot,
    [string]$OutputDirectory
)

$ErrorActionPreference = 'Stop'
if (-not $ToolRoot) {
    $search = (Get-Item -LiteralPath $PSScriptRoot).Parent
    while ($search) {
        foreach ($relativePath in @('build-tools\portable', 'work\build-tools\portable')) {
            $candidate = Join-Path $search.FullName $relativePath
            if (Test-Path -LiteralPath $candidate) {
                $ToolRoot = $candidate
                break
            }
        }
        if ($ToolRoot) { break }
        $search = $search.Parent
    }
}
$toolRoot = $ToolRoot
if (-not $VisualCpp) {
    $VisualCpp = 'C:\Program Files (x86)\Microsoft Visual Studio 10.0\VC'
    if ($toolRoot) {
        $portable = Join-Path $toolRoot 'vc_stdamd64\Program Files(64)\Microsoft Visual Studio 10.0\VC'
        if (Test-Path -LiteralPath $portable) { $VisualCpp = $portable }
    }
}
if (-not $VisualCppHeaders) {
    $VisualCppHeaders = Join-Path $VisualCpp 'include'
    if ($toolRoot -and -not (Test-Path -LiteralPath $VisualCppHeaders)) {
        $VisualCppHeaders = Join-Path $toolRoot 'vc_stdx86\Program Files\Microsoft Visual Studio 10.0\VC\include'
    }
}
if (-not $WindowsSdk) {
    $WindowsSdk = 'C:\Program Files\Microsoft SDKs\Windows\v7.1'
    if ($toolRoot) {
        $portable = Join-Path $toolRoot 'WinSDKBuild_amd64\Program Files\Microsoft SDKs\Windows\v7.1'
        if (Test-Path -LiteralPath $portable) { $WindowsSdk = $portable }
    }
}
$compilerBin = Join-Path $VisualCpp 'bin\amd64'
$compiler = Join-Path $compilerBin 'cl.exe'
$linker = Join-Path $compilerBin 'link.exe'
$sdkInclude = Join-Path $WindowsSdk 'Include'
$sdkLibrary = Join-Path $WindowsSdk 'Lib\x64'
$ptcToolkit = Join-Path $CreoRoot 'Common Files\M250\protoolkit'
$ptcInclude = Join-Path $ptcToolkit 'includes'
$ptcLibDir = Join-Path $ptcToolkit 'x86e_win64\obj'
$ptcLibrary = Join-Path $ptcLibDir 'protk_dll.lib'
$readerLibs = @((Join-Path $ptcLibDir 'protoolkit.lib'), (Join-Path $ptcLibDir 'pt_asynchronous.lib'))
foreach ($required in @($compiler,$linker,$sdkInclude,$sdkLibrary,$VisualCppHeaders,$ptcInclude,$ptcLibrary) + $readerLibs) {
    if (-not (Test-Path -LiteralPath $required)) { throw "Missing build dependency $required" }
}

$output = if ($OutputDirectory) { [IO.Path]::GetFullPath($OutputDirectory) } else { Join-Path $PSScriptRoot 'bin\2.2.0' }
New-Item -Path $output -ItemType Directory -Force | Out-Null
$oldInclude = $env:INCLUDE
$oldLibrary = $env:LIB
$oldPath = $env:PATH
try {
    $env:INCLUDE = "$VisualCppHeaders;$sdkInclude"
    $env:LIB = "$(Join-Path $VisualCpp 'lib\amd64');$sdkLibrary"
    $env:PATH = "$compilerBin;$oldPath"
    $flags = @('/nologo','/c','/MT','/O2','/Gy','/W4','/WX','/wd4127','/GS','/fp:precise','/DPRO_MACHINE=36','/DPRO_OS=4',"/I$ptcInclude")
    $objects = foreach ($module in @('bridge','feature_edit','delivery','model_parameters','spatial_properties','view_focus',
        'assembly','assembly_inspect','assembly_constraints','assembly_analysis','clearance_scan','assembly_explode',
        'sketch','cut','revolve','sweep','surface','hole','slot','chamfer','round','pattern','sheet_base','sheet_bend')) {
        $source = Join-Path $PSScriptRoot "$module.c"
        $object = Join-Path $output "$module.obj"
        & $compiler @flags "/Fo$object" $source | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "Creo TOOLKIT compilation failed for $module ($LASTEXITCODE)." }
        $object
    }
    $systemLibs = @('libcmt.lib','kernel32.lib','user32.lib','wsock32.lib','advapi32.lib','mpr.lib',
        'winspool.lib','netapi32.lib','psapi.lib','gdi32.lib','shell32.lib','comdlg32.lib','ole32.lib','ws2_32.lib')
    $dll = Join-Path $output 'creo2_agent.dll'
    $linkFlags = @('/nologo','/machine:amd64','/subsystem:console','/debug:none','/opt:ref')
    $dllObject = Join-Path $output 'dll.obj'
    & $compiler @flags "/Fo$dllObject" (Join-Path $PSScriptRoot 'dll.c')
    if ($LASTEXITCODE -ne 0) { throw "Creo DLL compilation failed ($LASTEXITCODE)." }
    & $linker @linkFlags /dll "/out:$dll" $dllObject @objects $ptcLibrary @systemLibs
    if ($LASTEXITCODE -ne 0) { throw "Creo TOOLKIT linking failed ($LASTEXITCODE)." }
    $readerObject = Join-Path $output 'reader.obj'
    $reader = Join-Path $output 'creo2_reader.exe'
    & $compiler @flags "/Fo$readerObject" (Join-Path $PSScriptRoot 'reader.cpp')
    if ($LASTEXITCODE -ne 0) { throw "Creo reader compilation failed ($LASTEXITCODE)." }
    & $linker @linkFlags "/out:$reader" $readerObject @objects @readerLibs libcpmt.lib @systemLibs
    if ($LASTEXITCODE -ne 0) { throw "Creo reader linking failed ($LASTEXITCODE)." }
    Get-Item -LiteralPath $dll,$reader | Select-Object FullName,Length
} finally {
    $env:INCLUDE = $oldInclude
    $env:LIB = $oldLibrary
    $env:PATH = $oldPath
}
