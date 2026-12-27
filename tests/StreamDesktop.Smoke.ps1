# Run the Desktop lifetime command against private files while the resident app continues running.
param([string]$Executable = (Join-Path $PSScriptRoot '..\build\x64\Release\CouchSwitch.exe'))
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
    Write-Flag 'stream.watch'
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
    Check 'short gap keeps Desktop running' (!$p.HasExited)
    Remove-Item -LiteralPath "$dir\client"
    Start-Sleep -Milliseconds 2600
    Check 'normal disconnect keeps Desktop resumable' (!$p.HasExited)
    Remove-Item -LiteralPath "$dir\stream.active","$dir\stream.display"
    Start-Sleep -Milliseconds 1100
    Check 'idle cleanup does not end a paused Desktop' (!$p.HasExited)
    Write-Flag 'client'
    Start-Sleep -Milliseconds 850
    Check 'a second connection uses the same Desktop' (!$p.HasExited)
    Remove-Item -LiteralPath "$dir\stream.watch"
    Check 'explicit Undo releases the cached Desktop command' ($p.WaitForExit(2500) -and !$p.ExitCode)
} finally {
    if ($p -and !$p.HasExited) { $p.Kill() }
    $env:COUCHSWITCH_FAKE_STREAM = $null
    $env:COUCHSWITCH_DATA_DIR = $null
    Remove-Item -LiteralPath $dir -Recurse -Force
}
