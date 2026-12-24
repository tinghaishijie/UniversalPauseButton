# A stand-in for a Sony BRAVIA TV's network interface, for tests\Tv.Smoke.ps1.
# Speaks just enough of the REST API (JSON-RPC over HTTP) and IRCC for the app.
#   GET /state                       -> the mock's current state as JSON
#   GET /control?name=value&...      -> change the mock (power, hdmi, psk, failNext, volumeUnsupported)
param(
    [int]$Port = 18766,
    [string]$Psk = ''
)

$ErrorActionPreference = 'Stop'
$listener = New-Object System.Net.HttpListener
$listener.Prefixes.Add("http://localhost:$Port/")
$listener.Start()

$tv = @{
    power = $false; hdmi = 0; volume = 10; mute = $false
    psk = $Psk                  # '' = no key required
    ignorePower = 0             # acknowledge power-on without changing state
    ignoreInput = 0             # acknowledge input changes without applying them
    failNext = 0                # answer this many requests with HTTP 503 first
    delayNext = 0               # milliseconds before answering the next TV request
    volumeUnsupported = $false  # refuse the REST volume calls, as with a soundbar
    requests = 0; ircc = @()
}

function Reply($ctx, [int]$status, [string]$body) {
    $bytes = [Text.Encoding]::UTF8.GetBytes($body)
    $ctx.Response.StatusCode = $status
    $ctx.Response.ContentType = 'application/json'
    $ctx.Response.ContentLength64 = $bytes.Length
    $ctx.Response.OutputStream.Write($bytes, 0, $bytes.Length)
    $ctx.Response.Close()
}
function Ok([string]$result) { '{"result":[' + $result + '],"id":1}' }
function Err([int]$code, [string]$text) { '{"error":[' + $code + ',"' + $text + '"],"id":1}' }
function Bool($value) { if ($value) { 'true' } else { 'false' } }

while ($listener.IsListening) {
    try { $ctx = $listener.GetContext() } catch { break }
    try {
        $path = $ctx.Request.Url.AbsolutePath
        if ($path -eq '/state') {
            $ircc = ($tv.ircc | ForEach-Object { '"' + $_ + '"' }) -join ','
            Reply $ctx 200 ('{"power":' + (Bool $tv.power) + ',"hdmi":' + $tv.hdmi + ',"volume":' + $tv.volume +
                ',"mute":' + (Bool $tv.mute) + ',"requests":' + $tv.requests + ',"ircc":[' + $ircc + ']}')
            continue
        }
        if ($path -eq '/control') {
            $q = $ctx.Request.QueryString
            foreach ($name in $q.AllKeys) {
                switch ($name) {
                    'power' { $tv.power = $q[$name] -eq '1' }
                    'hdmi' { $tv.hdmi = [int]$q[$name] }
                    'psk' { $tv.psk = $q[$name] }
                    'ignorePower' { $tv.ignorePower = [int]$q[$name] }
                    'ignoreInput' { $tv.ignoreInput = [int]$q[$name] }
                    'failNext' { $tv.failNext = [int]$q[$name] }
                    'delayNext' { $tv.delayNext = [int]$q[$name] }
                    'volumeUnsupported' { $tv.volumeUnsupported = $q[$name] -eq '1' }
                    'stop' { Reply $ctx 200 '{}'; $listener.Stop(); exit 0 }
                }
            }
            Reply $ctx 200 '{}'
            continue
        }

        $tv.requests++
        if ($tv.delayNext -gt 0) { Start-Sleep -Milliseconds $tv.delayNext; $tv.delayNext = 0 }
        $body = (New-Object IO.StreamReader($ctx.Request.InputStream, [Text.Encoding]::UTF8)).ReadToEnd()
        if ($tv.failNext -gt 0) { $tv.failNext--; Reply $ctx 503 'busy'; continue }
        $authed = ($tv.psk -eq '') -or ($ctx.Request.Headers['X-Auth-PSK'] -eq $tv.psk)

        if ($path -eq '/sony/ircc') {
            if (-not $authed) { Reply $ctx 403 'Forbidden'; continue }
            if ($ctx.Request.Headers['SOAPACTION'] -ne '"urn:schemas-sony-com:service:IRCC:1#X_SendIRCC"') { Reply $ctx 500 'bad SOAPACTION'; continue }
            if ($body -match '<IRCCCode>(.+?)</IRCCCode>') { $tv.ircc += $Matches[1] }
            Reply $ctx 200 '<ok/>'
            continue
        }

        $request = $body | ConvertFrom-Json
        $method = $request.method
        $param = if ($request.params.Count -gt 0) { $request.params[0] } else { $null }
        if (-not $authed -and $method -ne 'getPowerStatus' -and $method -ne 'getInterfaceInformation') {
            Reply $ctx 403 (Err 403 'Forbidden')
            continue
        }

        switch ("$path`:$method") {
            '/sony/system:getPowerStatus' { $s = if ($tv.power) { 'active' } else { 'standby' }; Reply $ctx 200 (Ok ('{"status":"' + $s + '"}')) }
            '/sony/system:setPowerStatus' {
                if ($param.status -and $tv.ignorePower -gt 0) { $tv.ignorePower-- }
                else { $tv.power = [bool]$param.status }
                Reply $ctx 200 (Ok '')
            }
            '/sony/system:getSystemInformation' { Reply $ctx 200 (Ok '{"product":"TV","model":"MOCK-TV","macAddr":"AA:BB:CC:DD:EE:FF"}') }
            '/sony/avContent:setPlayContent' {
                if (-not $tv.power) { Reply $ctx 200 (Err 40005 'Display Is Turned off') }
                elseif ($tv.ignoreInput -gt 0) { $tv.ignoreInput--; Reply $ctx 200 (Ok '') }
                elseif ($param.uri -match '^extInput:hdmi\?port=(\d+)$') { $tv.hdmi = [int]$Matches[1]; Reply $ctx 200 (Ok '') }
                else { Reply $ctx 200 (Err 3 'Illegal Argument') }
            }
            '/sony/avContent:getPlayingContentInfo' {
                if (-not $tv.power) { Reply $ctx 200 (Err 40005 'Display Is Turned off') }
                else { Reply $ctx 200 (Ok ('{"uri":"extInput:hdmi?port=' + $tv.hdmi + '","source":"extInput:hdmi"}')) }
            }
            '/sony/audio:setAudioVolume' {
                if ($tv.volumeUnsupported) { Reply $ctx 200 (Err 40800 'Target Not Supported') }
                else {
                    $v = [string]$param.volume
                    if ($v.StartsWith('+') -or $v.StartsWith('-')) { $tv.volume += [int]$v } else { $tv.volume = [int]$v }
                    Reply $ctx 200 (Ok '')
                }
            }
            '/sony/audio:setAudioMute' {
                if ($tv.volumeUnsupported) { Reply $ctx 200 (Err 40800 'Target Not Supported') }
                else { $tv.mute = [bool]$param.status; Reply $ctx 200 (Ok '') }
            }
            '/sony/audio:getVolumeInformation' {
                if ($tv.volumeUnsupported) { Reply $ctx 200 (Err 40800 'Target Not Supported') }
                else { Reply $ctx 200 (Ok ('[{"target":"speaker","volume":' + $tv.volume + ',"mute":' + (Bool $tv.mute) + ',"maxVolume":100,"minVolume":0}]')) }
            }
            default { Reply $ctx 200 (Err 12 'No Such Method') }
        }
    }
    catch {
        try { Reply $ctx 500 $_.Exception.Message } catch { }
    }
}
