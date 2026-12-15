param(
    [string]$PluginDirectory = "$env:ProgramData\aviutl2\Plugin\AviUtlSubtitler",
    [string]$Python = "",
    [switch]$SkipDependencies
)
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$binary = Join-Path $root 'dist\AviUtlSubtitler\AviUtlSubtitler.aux2'
if (!(Test-Path -LiteralPath $binary)) { throw 'Build the plugin using build_plugin.cmd first.' }
$venvPython = Join-Path $root '.venv\Scripts\python.exe'
if ($SkipDependencies -and $Python) {
    $venvPython = (Resolve-Path -LiteralPath $Python).Path
} elseif (!(Test-Path -LiteralPath $venvPython)) {
    if (!$Python) {
        $Python = & py -3.11 -c 'import sys; print(sys.executable)'
        if ($LASTEXITCODE -ne 0 -or !$Python) { throw 'Python 3.11を導入するか、-Pythonでpython.exeの場所を指定してください。' }
    }
    & $Python -m venv (Join-Path $root '.venv')
    if ($LASTEXITCODE -ne 0) { throw 'Failed to create Python environment.' }
}
if (!$SkipDependencies) {
    & $venvPython -m pip install --upgrade pip --no-cache-dir --disable-pip-version-check
    if ($LASTEXITCODE -ne 0) { throw 'Failed to update pip.' }
    & $venvPython -m pip install -r (Join-Path $root 'requirements.txt') --no-cache-dir --disable-pip-version-check
    if ($LASTEXITCODE -ne 0) { throw 'Failed to install transcription dependencies.' }
}
& $venvPython -c 'import faster_whisper, av, numpy'
if ($LASTEXITCODE -ne 0) { throw 'Python dependencies are not installed.' }
New-Item -ItemType Directory -Path $PluginDirectory -Force | Out-Null
$targetBinary = Join-Path $PluginDirectory 'AviUtlSubtitler.aux2'
if (Get-Process aviutl2 -ErrorAction SilentlyContinue) { throw 'AviUtl2を終了してから導入してください。' }
if (Test-Path -LiteralPath $targetBinary) {
    $backup = Join-Path $env:LOCALAPPDATA ('AviUtlSubtitler\Backups\' + [DateTime]::Now.ToString('yyyyMMddHHmmss'))
    New-Item -ItemType Directory -Path $backup -Force | Out-Null
    Copy-Item -LiteralPath $targetBinary -Destination (Join-Path $backup 'AviUtlSubtitler.aux2')
}
Copy-Item -LiteralPath $binary -Destination $targetBinary -Force
$iniPath = Join-Path $PluginDirectory 'AviUtlSubtitler.ini'
if (Test-Path -LiteralPath $iniPath) {
    $lines = [IO.File]::ReadAllLines($iniPath)
    if ($lines -notcontains '[Subtitler]') { throw 'Unknown configuration. Restore the original INI before upgrading.' }
    Copy-Item -LiteralPath $iniPath -Destination ($iniPath + '.' + [Guid]::NewGuid().ToString('N') + '.bak')
} else { $lines = @('[Subtitler]') }
$inSection = $false
$updated = foreach ($line in $lines) {
    if ($line -match '^\s*\[') { $inSection = $line -eq '[Subtitler]' }
    if ($inSection -and $line -match '^\s*(python|worker)\s*=') { continue }
    $line
    if ($line -eq '[Subtitler]') {
        "python=$venvPython"
        "worker=$(Join-Path $root 'bridge_worker.py')"
    }
}
[IO.File]::WriteAllLines($iniPath,[string[]]$updated,[Text.Encoding]::Unicode)
Copy-Item -LiteralPath (Join-Path $root 'tools\sdk\license.txt') -Destination (Join-Path $PluginDirectory 'SDK-LICENSE.txt') -Force
Write-Host "Installed: $PluginDirectory"
Write-Host 'Restart AviUtl2, then open Subtitler 2 from its window menu.'
