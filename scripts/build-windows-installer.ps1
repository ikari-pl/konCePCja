# The ZIP is already closed. Relink only the installer copy with WinSparkle.
param([Parameter(Mandatory)][ValidateSet("Win32","x64","ARM64")][string]$Arch)
$ErrorActionPreference = 'Stop'
$root = (Get-Location).Path
$stage = Join-Path $root "release/koncepcja-windows-$Arch"
$version = (Get-Content .release-please-manifest.json -Raw | ConvertFrom-Json).'.'
if ($version -notmatch '^\d+\.\d+\.\d+$') { throw 'Invalid version' }
if ($env:SPARKLE_PUBLIC_KEY -notmatch '^[A-Za-z0-9+/]{43}=$') { throw 'Invalid update public key' }

function Get-PinnedDownload($Url, $File, $Hash) {
    Invoke-WebRequest -Uri $Url -OutFile $File -MaximumRetryCount 3
    if ((Get-FileHash $File -Algorithm SHA256).Hash -ne $Hash) { throw "Bad SHA-256 for $File" }
}

Get-PinnedDownload 'https://github.com/vslavik/winsparkle/releases/download/v0.9.4/WinSparkle-0.9.4.zip' 'winsparkle.zip' '6037df37fc263bd1650a1c4949681a9d40ffe991d01f35892a406cb5d103c976'
Expand-Archive winsparkle.zip -DestinationPath $env:RUNNER_TEMP
$sdk = Join-Path $env:RUNNER_TEMP 'WinSparkle-0.9.4'
cmake -B build-release-flag "-DKONCPC_WINSPARKLE_DIR:PATH=$sdk" "-DKONCPC_SPARKLE_KEY=$env:SPARKLE_PUBLIC_KEY"
if ($LASTEXITCODE) { throw 'Installer configure failed' }
cmake --build build-release-flag --config Release --target koncepcja -j 4
if ($LASTEXITCODE) { throw 'Installer link failed' }
Copy-Item 'build-release-flag/Release/koncepcja.exe' $stage -Force
Copy-Item "$sdk/$Arch/Release/WinSparkle.dll" $stage
Copy-Item "$sdk/COPYING" "$stage/WinSparkle-LICENSE.txt"
Copy-Item "$sdk/COPYING.expat" "$stage/Expat-LICENSE.txt"

Get-PinnedDownload 'https://github.com/jrsoftware/issrc/releases/download/is-6_7_4/innosetup-6.7.4.exe' 'inno.exe' 'a549929319f9120716677c685535ca4671e4b937b5fdc87e2585f32d8eb30e8c'
$inno = Join-Path $env:RUNNER_TEMP 'inno'
$setup = Start-Process -FilePath "$root/inno.exe" -Wait -PassThru -ArgumentList "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CURRENTUSER /DIR=`"$inno`""
if ($setup.ExitCode) { throw 'Inno Setup install failed' }
& "$inno/ISCC.exe" "/DVersion=$version" "/DArch=$Arch" "/DStage=$stage" "/O$root/release" scripts/windows-installer.iss
if ($LASTEXITCODE) { throw 'ISCC failed' }
