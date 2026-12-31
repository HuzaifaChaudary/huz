# Installs huz on Windows: irm https://raw.githubusercontent.com/HuzaifaChaudary/huz/main/install.ps1 | iex
# It downloads one file, checks it, puts it into %LOCALAPPDATA%\Programs\huz, or the folder that HUZ_BIN names, and adds
# that folder to the PATH of this user. No administrator rights.
$ErrorActionPreference = "Stop"
$file = "huz-windows-x86_64.exe"
$from = if ($env:HUZ_FROM) { $env:HUZ_FROM } else { "https://github.com/HuzaifaChaudary/huz/releases/latest/download" }
$bin = if ($env:HUZ_BIN) { $env:HUZ_BIN } else { Join-Path $env:LOCALAPPDATA "Programs\huz" }

New-Item -ItemType Directory -Force $bin | Out-Null
$new = Join-Path $bin "huz-new.exe"
Invoke-WebRequest "$from/$file" -OutFile $new -UseBasicParsing
$sums = (Invoke-WebRequest "$from/SHA256SUMS" -UseBasicParsing).Content
if ($sums -is [byte[]]) { $sums = [Text.Encoding]::ASCII.GetString($sums) }
$sum = (Get-FileHash $new -Algorithm SHA256).Hash.ToLower()
if (-not ($sums -split "`n" | Where-Object { $_.Trim() -eq "$sum  $file" })) {
  Remove-Item $new
  throw "huz: the download is damaged, please try again."
}
Move-Item -Force $new (Join-Path $bin "huz.exe")
$path = [Environment]::GetEnvironmentVariable("Path", "User")
if (($path -split ";") -notcontains $bin) {
  [Environment]::SetEnvironmentVariable("Path", "$bin;$path", "User")
  $env:Path = "$bin;$env:Path"
}
Write-Host "$(& (Join-Path $bin 'huz.exe') --version) is now in $bin"
Write-Host "Open a new terminal, then try: huz run hello.huz"
