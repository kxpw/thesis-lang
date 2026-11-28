& {
    $ErrorActionPreference = 'Stop'
    $architecture = [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture
    if ($architecture -ne 'X64') { throw "Unsupported Windows architecture: $architecture" }

    $asset = 'thesis-windows-x64.exe'
    $base = 'https://github.com/kxpw/thesis-lang/releases/latest/download'
    $bin = Join-Path $env:LOCALAPPDATA 'Thesis\bin'
    $destination = Join-Path $bin 'thesis.exe'
    $curl = (Get-Command curl.exe -CommandType Application).Source
    $null = New-Item -ItemType Directory -Path $bin -Force
    $tmp = New-Item -ItemType Directory -Path (Join-Path $bin ([guid]::NewGuid().ToString()))
    try {
        foreach ($file in @("$asset.sha256", $asset)) {
            & $curl --proto '=https' --proto-redir '=https' --tlsv1.2 -fsSL --retry 2 --connect-timeout 15 -o (Join-Path $tmp.FullName $file) "$base/$file"
            if ($LASTEXITCODE -ne 0) {
                throw "Could not download $file. See https://github.com/kxpw/thesis-lang/releases."
            }
        }
        $binary = Join-Path $tmp.FullName $asset
        $expected = (Get-Content -LiteralPath (Join-Path $tmp.FullName "$asset.sha256") -Raw).Trim()
        if ($expected -notmatch '^[a-fA-F0-9]{64}$' -or (Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash -ne $expected) {
            throw 'SHA-256 mismatch; nothing installed.'
        }
        if ([IO.Directory]::Exists($destination)) { throw "$destination is a directory." }
        if ([IO.File]::Exists($destination)) {
            [IO.File]::Replace($binary, $destination, (Join-Path $tmp.FullName 'previous-thesis.exe'))
        } else {
            [IO.File]::Move($binary, $destination)
        }
    } finally {
        Remove-Item -LiteralPath $tmp.FullName -Recurse -Force
    }

    if (($env:Path -split ';') -notcontains $bin) { $env:Path = "$bin;$env:Path" }
    Write-Host "Installed $destination"
    Write-Host 'Thesis is ready in this PowerShell session. Add the install directory to your user PATH to use it in new terminals.'
}
