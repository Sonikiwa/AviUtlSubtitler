$ErrorActionPreference = "Stop"

$python = Join-Path $PSScriptRoot '.venv\Scripts\python.exe'
if (!(Test-Path -LiteralPath $python)) { throw 'Run install_plugin.ps1 to prepare Python first.' }
Set-Location -LiteralPath $PSScriptRoot
& $python -m pip install pyinstaller --no-cache-dir --disable-pip-version-check
if ($LASTEXITCODE -ne 0) { throw 'Failed to install PyInstaller.' }
& $python -m PyInstaller `
    --noconfirm `
    --clean `
    --windowed `
    --name AviUtlSubtitler `
    --distpath dist\Standalone `
    --collect-all faster_whisper `
    AviUtlSubtitler.py
if ($LASTEXITCODE -ne 0) { throw 'Failed to build standalone application.' }

Write-Host ""
Write-Host "作成完了: dist\Standalone\AviUtlSubtitler\AviUtlSubtitler.exe"
