param(
    [Parameter(Mandatory=$true)][string]$Python,
    [Parameter(Mandatory=$true)][string]$BuildDirectory
)

$ErrorActionPreference = 'Stop'
$destination = [IO.Path]::GetFullPath($BuildDirectory)
New-Item -ItemType Directory -Force $destination | Out-Null
$ErrorActionPreference = 'Continue'   # PyInstaller reports progress on stderr
& $Python -m PyInstaller --noconfirm --windowed --onedir --noupx `
    --name 'VandalHearts-FMV-Converter' `
    --exclude-module _hashlib --exclude-module ssl --exclude-module _ssl --exclude-module _socket `
    --exclude-module _bz2 --exclude-module _lzma `
    --specpath (Join-Path $destination 'spec') `
    --workpath (Join-Path $destination 'work') `
    --distpath (Join-Path $destination 'dist') `
    (Join-Path $PSScriptRoot 'vh_vita_movies_gui.py')
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
