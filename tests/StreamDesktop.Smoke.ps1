# Run the Desktop lifetime command against private files while the resident app continues running.
param([string]$Executable = (Join-Path $PSScriptRoot '..\x64\Release\CouchSwitch.exe'))
$ErrorActionPreference = 'Stop'
$Executable = (Resolve-Path -LiteralPath $Executable).Path
$dir = Join-Path ([IO.Path]::GetTempPath()) ('cs-desktop-' + [Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($dir)
$env:COUCHSWITCH_DATA_DIR = $dir
$env:COUCHSWITCH_FAKE_STREAM = Join-Path $dir 'client'
function Write-Flag([string]$Name) { [IO.File]::WriteAllText((Join-Path $dir $Name),'test') }
function Start-Desktop { Start-Process -FilePath $Executable -ArgumentList '--stream-desktop' -PassThru -WindowStyle Hidden }
function Check([string]$Label, [bool]$Valid) { if (!$Valid) {throw "FAIL $Label"}; "PASS $Label" }
try {
    Write-Flag 'stream.active'
    Write-Flag 'stream.display'
    $p = Start-Desktop
    Start-Sleep -Milliseconds 1350
    Check 'stays alive during handshake' (!$p.HasExited)
    Write-Flag 'client'
    Start-Sleep -Milliseconds 700
    Remove-Item -LiteralPath "$dir\client"
    Start-Sleep -Milliseconds 300
    Write-Flag 'client'
    Start-Sleep -Milliseconds 1200
    Check 'short gap keeps the same virtual display' (!$p.HasExited)
    Remove-Item -LiteralPath "$dir\client"
    Check 'full disconnect ends Desktop before screen restoration' ($p.WaitForExit(1700) -and !$p.ExitCode)
    Check 'leaves the snapshot for Undo' (Test-Path "$dir\stream.display")
    Write-Flag 'client'
    $p = Start-Desktop
    Start-Sleep -Milliseconds 550
    Write-Flag 'stream.sleep'
    Check 'sleep ends Desktop even if Sunshine holds stale ports' ($p.WaitForExit(1200) -and !$p.ExitCode)
    Remove-Item -LiteralPath "$dir\stream.sleep"
    $p = Start-Desktop
    Start-Sleep -Milliseconds 550
    Write-Flag 'stream.display'
    Check 'does not follow a replacement session' ($p.WaitForExit(1200) -and !$p.ExitCode)
} finally {
    if ($p -and !$p.HasExited) { $p.Kill() }
    $env:COUCHSWITCH_FAKE_STREAM = $null
    $env:COUCHSWITCH_DATA_DIR = $null
    Remove-Item -LiteralPath $dir -Recurse -Force
}
