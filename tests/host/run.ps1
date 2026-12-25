# Run the host unit tests for the input method (Windows side).
# Requires WSL distro with gcc: wsl -d diskOS-Disco -- bash -lc "apt-get install -y gcc"
$ErrorActionPreference = 'Stop'
$wslDistro = if ($env:WSL_DISTRO) { $env:WSL_DISTRO } else { 'diskOS-Disco' }
$dir = '/mnt/' + ($PSScriptRoot -replace ':\\\\', '/' -replace '\\', '/').ToLower().Substring(0,1) + ($PSScriptRoot -replace ':\\\\', '/' -replace '\\', '/').Substring(2)
foreach($f in 'test_ime.c','stub_dict.c','stub_hist.c','stub_adopt.c','stub_settings.c','run.sh'){
    if(-not (Test-Path (Join-Path $PSScriptRoot $f))){ throw "missing $f in $PSScriptRoot" }
}
& wsl -d $wslDistro -- bash -lc "cd '$dir' && bash run.sh"
exit $LASTEXITCODE