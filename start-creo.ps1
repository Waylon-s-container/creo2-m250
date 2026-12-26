[CmdletBinding()]
param(
    [string]$CreoRoot = 'C:\Program Files\PTC\Creo 2.0',
    [string]$Session = (Join-Path $PSScriptRoot 'session'),
    [switch]$AllowParallel
)

$ErrorActionPreference = 'Stop'
$sessionPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Session)
$readyPath = Join-Path $sessionPath 'ready.json'
if (Test-Path -LiteralPath $readyPath) {
    $ready = Get-Content -LiteralPath $readyPath -Encoding UTF8 -Raw | ConvertFrom-Json -ErrorAction SilentlyContinue
    if ($ready.pid -gt 0 -and
        (Get-Process -Id $ready.pid -ErrorAction SilentlyContinue | Where-Object ProcessName -eq xtop)) {
        if ($ready.protocol -ne 9 -or $ready.bridge_version -ne '2.2.0') {
            throw "Save and exit the older Creo MCP session in $sessionPath before upgrading it."
        }
        Write-Output "Creo 2.0 MCP is already running in $sessionPath."
        return
    }
}

if ([Environment]::UserName -eq 'CodexSandboxOffline') {
    throw 'Start Creo from PowerShell in your Windows desktop session. The Codex restricted account cannot load the Creo 2.0 runtime.'
}

if (-not $AllowParallel -and (Get-Process -Name parametric,xtop -ErrorAction SilentlyContinue)) {
    throw 'Use -AllowParallel to start this Creo MCP session alongside an open Creo session.'
}

$binaryDirectory = Join-Path $CreoRoot 'Parametric\bin'
$creo = Join-Path $binaryDirectory 'parametric.exe'
$profile = Join-Path $binaryDirectory 'parametric.psf'
$template = Join-Path $CreoRoot 'Common Files\M250\templates\mmns_part_solid.prt'
$sheetTemplate = Join-Path $CreoRoot 'Common Files\M250\templates\mmns_part_sheetmetal.prt'
$assemblyTemplate = Join-Path $CreoRoot 'Common Files\M250\templates\mmns_asm_design.asm'
$dll = Join-Path $PSScriptRoot 'bin\2.2.0\creo2_agent.dll'
foreach ($file in @($creo, $profile, $template, $assemblyTemplate, $dll)) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Required file is missing: $file" }
}

$textPath = Join-Path $sessionPath 'text'
$modelsPath = Join-Path $sessionPath 'models'
$queuePath = Join-Path $sessionPath 'queue'
New-Item -ItemType Directory -Path @($textPath, $modelsPath, $queuePath) -Force | Out-Null
$registryPath = Join-Path $modelsPath 'protk.dat'
@(
    'NAME Creo2_MCP'
    "EXEC_FILE $dll"
    "TEXT_DIR $textPath"
    'STARTUP dll'
    'REVISION 18'
    'FAIL_TOL TRUE'
    'END'
) | Set-Content -LiteralPath $registryPath -Encoding ASCII

$previousSession = $env:CREO2_BRIDGE_SESSION
$previousTemplate = $env:CREO2_BRIDGE_TEMPLATE
$previousSheetTemplate = $env:CREO2_BRIDGE_SHEET_TEMPLATE
$previousAssemblyTemplate = $env:CREO2_BRIDGE_ASM_TEMPLATE
$previousLanguage = @{}
try {
    foreach ($name in 'LANG', 'PRO_LANG') {
        $previousLanguage[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
        $windowsValue = [Environment]::GetEnvironmentVariable($name, 'User')
        if ($null -eq $windowsValue) {
            $windowsValue = [Environment]::GetEnvironmentVariable($name, 'Machine')
        }
        Set-Item -LiteralPath "Env:$name" -Value $windowsValue
    }
    $env:CREO2_BRIDGE_SESSION = $sessionPath
    $env:CREO2_BRIDGE_TEMPLATE = $template
    $env:CREO2_BRIDGE_SHEET_TEMPLATE = $sheetTemplate
    $env:CREO2_BRIDGE_ASM_TEMPLATE = $assemblyTemplate
    $started = Start-Process -FilePath $creo -ArgumentList ('"' + $profile + '"') -WorkingDirectory $modelsPath -WindowStyle Hidden -PassThru
    Write-Output "Started Creo 2.0 (launcher PID $($started.Id)) in $sessionPath."
} finally {
    $env:CREO2_BRIDGE_SESSION = $previousSession
    $env:CREO2_BRIDGE_TEMPLATE = $previousTemplate
    $env:CREO2_BRIDGE_SHEET_TEMPLATE = $previousSheetTemplate
    $env:CREO2_BRIDGE_ASM_TEMPLATE = $previousAssemblyTemplate
    foreach ($name in $previousLanguage.Keys) {
        Set-Item -LiteralPath "Env:$name" -Value $previousLanguage[$name]
    }
}
