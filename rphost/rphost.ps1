# Start, stop and inspect rphost (the PS5 hosting "Play together" by itself).
#   rphost.ps1 start | stop | status | codes   -Ip <the console's address>
# The address can also be set once in the PS5_IP environment variable.
# The console needs the main payload running (port 9113) and an ELF loader (9021).
param(
    [ValidateSet('start', 'stop', 'status', 'codes')][string]$Action = 'start',
    [string]$Ip = $env:PS5_IP
)
$ErrorActionPreference = 'Stop'
if (-not $Ip) { throw "give the console's address: rphost.ps1 $Action -Ip 192.168.1.50" }

function Send-Control([string]$word) {
    $c = New-Object Net.Sockets.TcpClient
    try {
        $c.Connect($Ip, 9161)
        $s = $c.GetStream()
        $b = [Text.Encoding]::ASCII.GetBytes("$word`n")
        $s.Write($b, 0, $b.Length)
        (New-Object IO.StreamReader($s)).ReadToEnd().Trim()
    }
    catch { "not running" }
    finally { $c.Close() }
}

function Read-Bytes($stream, [int]$count) {
    $buf = New-Object byte[] $count
    $at = 0
    while ($at -lt $count) {
        $n = $stream.Read($buf, $at, $count - $at)
        if ($n -le 0) { throw "the console closed the connection" }
        $at += $n
    }
    , $buf
}

# the two play codes the program wrote on the console
function Get-Codes {
    $c = New-Object Net.Sockets.TcpClient
    try {
        $c.Connect($Ip, 9113)
        $s = $c.GetStream()
        $path = [Text.Encoding]::ASCII.GetBytes('/user/data/ps5suite/rphost_codes.txt')
        [byte[]]$req = @(0x13) + [BitConverter]::GetBytes([uint32]$path.Length) + $path
        $s.Write($req, 0, $req.Length)
        $head = Read-Bytes $s 5
        $body = Read-Bytes $s ([BitConverter]::ToUInt32($head, 1))
        if ($head[0] -ne 3) { throw "no codes yet: start rphost once" }
        $data = Read-Bytes $s ([int][BitConverter]::ToUInt64($body, 0))
        foreach ($line in [Text.Encoding]::ASCII.GetString($data) -split "`n") {
            if ($line -match '^(owner|friend)=(\w{4})(\w{4})(\w{4})') {
                $who = if ($Matches[1] -eq 'owner') { 'you   ' } else { 'friend' }
                "$who  $($Matches[2])-$($Matches[3])-$($Matches[4])"
            }
        }
    }
    finally { $c.Close() }
}

switch ($Action) {
    'start' {
        $elf = Join-Path $PSScriptRoot 'rphost.elf'          # beside the script in a release
        if (-not (Test-Path $elf)) { $elf = Join-Path $PSScriptRoot 'build\rphost.elf' }
        if (-not (Test-Path $elf)) { throw "not built: run rphost/build.sh in WSL first" }
        $bytes = [IO.File]::ReadAllBytes($elf)
        $c = New-Object Net.Sockets.TcpClient
        try { $c.Connect($Ip, 9021); $c.GetStream().Write($bytes, 0, $bytes.Length) }
        finally { $c.Close() }
        "sent $($bytes.Length) bytes"
        Start-Sleep 5
        Send-Control 'status'
    }
    'stop'   { Send-Control 'stop' }
    'status' { Send-Control 'status' }
    'codes'  { Get-Codes }
}
