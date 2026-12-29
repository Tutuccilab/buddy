# buddy installer for Windows: double-click install.bat, or  powershell -ExecutionPolicy Bypass -File install.ps1
# Nothing else is needed (no Anaconda, no Git, no administrator rights). macOS / Linux: install.sh (same steps).
#
#   -CPU                      do not install the NVIDIA build of PyTorch
#   -Folder "D:\buddy-app"    where to install (default: buddy-app in your user folder)
#   -NapariBuddyPath "..."    the napari-buddy folder (default: next to this one; downloaded when it is not there)
#
# In a git clone buddy is installed in the clone itself, so changes to the code work at once. Unpacked from a zip it
# is first copied to the buddy-app folder, so the download can be deleted. Running it again updates or repairs.
# 1. pixi (one program, a fixed version) makes the environment with Python and Java (pixi.toml, pixi.lock)
# 2. packaging\finish_install.py installs the Python packages (constraints\windows.txt) and the models

param(
    [switch]$CPU,
    [string]$Folder = (Join-Path $env:USERPROFILE "buddy-app"),
    [string]$NapariBuddyPath = ""
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"      # Windows PowerShell downloads very slowly with its progress bar on
$PixiVersion = "0.87.0"
$PixiSha256 = "1228849939ff63824c5747942f3b18afa6d8daca3803eab22e34f7e9a0587420"

function Copy-Version($From, $To, $Previous) {
    # the new version goes next to the old one first; the environment and the downloaded models move over, and the
    # rest of the old version (perhaps with your own notebooks and config files) is kept in $Previous
    $New = "$To.new"
    if (Test-Path $New) { Remove-Item $New -Recurse -Force }
    Copy-Item $From $New -Recurse
    if (Test-Path $To) {
        New-Item -ItemType Directory -Force $Previous | Out-Null
        $Old = Join-Path $Previous (Split-Path $To -Leaf)
        try { Move-Item $To $Old } catch { throw "Cannot replace $To - close buddy (and any window that uses that folder) and try again." }
        foreach ($keep in ".pixi", ".tools") {
            if (Test-Path "$Old\$keep") { Move-Item "$Old\$keep" "$New\$keep" }
        }
        if (Test-Path "$Old\buddy\models") { Get-ChildItem "$Old\buddy\models\*.pt" | Move-Item -Destination "$New\buddy\models" -Force }
    }
    Move-Item $New $To
}

try {
    $Options = @("--shortcut")
    $Source = $PSScriptRoot
    $App = $Source
    if (-not $NapariBuddyPath) { $NapariBuddyPath = Join-Path (Split-Path $Source) "napari-buddy" }
    if (-not (Test-Path "$Source\.git")) {
        $App = Join-Path $Folder "buddy"
        $Marker = Join-Path $Folder "installed-by-buddy.txt"
        if ((Test-Path $Folder) -and (Get-ChildItem $Folder -Force) -and -not (Test-Path $Marker)) {
            throw "$Folder already exists and was not made by this installer. Choose another folder with -Folder."
        }
        if ($Source -ne $App) {
            Write-Host "==> Copying buddy to $Folder"
            New-Item -ItemType Directory -Force $Folder | Out-Null
            "Made by buddy's installer. To uninstall buddy: delete this folder and the buddy shortcuts." | Set-Content $Marker
            $Previous = Join-Path $Folder ("previous-" + (Get-Date -Format "yyyyMMdd-HHmmss"))
            Copy-Version $Source $App $Previous
            if (Test-Path "$NapariBuddyPath\pyproject.toml") { Copy-Version $NapariBuddyPath "$Folder\napari-buddy" $Previous }
            else { $Options += "--update-napari-buddy" }     # the zip of GitHub has buddy only
            $NapariBuddyPath = "$Folder\napari-buddy"
        }
        # everything in one folder, so deleting it removes everything
        $env:PIXI_CACHE_DIR = "$Folder\cache\pixi"
        $env:UV_CACHE_DIR = "$Folder\cache\uv"
    }

    $Pixi = "$App\.tools\pixi-$PixiVersion\pixi.exe"
    if (-not (Test-Path $Pixi)) {
        Write-Host "==> Downloading pixi $PixiVersion"
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        $Tools = Split-Path $Pixi
        New-Item -ItemType Directory -Force $Tools | Out-Null
        $Zip = "$Tools\pixi.zip"
        Invoke-WebRequest -UseBasicParsing "https://github.com/prefix-dev/pixi/releases/download/v$PixiVersion/pixi-x86_64-pc-windows-msvc.zip" -OutFile $Zip
        if ((Get-FileHash $Zip -Algorithm SHA256).Hash -ne $PixiSha256) { Remove-Item $Zip; throw "The download of pixi is damaged; please try again." }
        Expand-Archive $Zip $Tools -Force
        Remove-Item $Zip
    }

    Write-Host "==> Python and Java"
    & $Pixi install --locked --manifest-path "$App\pixi.toml"
    if ($LASTEXITCODE -ne 0) { throw "Making the environment failed (see the lines above)." }
    $Options += "--napari-buddy", $NapariBuddyPath
    if ($CPU) { $Options += "--cpu" }
    & $Pixi run --locked --manifest-path "$App\pixi.toml" python "$App\packaging\finish_install.py" @Options
    if ($LASTEXITCODE -ne 0) { throw "The installation did not finish (see the lines above)." }

    Write-Host ""
    Write-Host "Done. Double-click 'buddy' on your desktop to start." -ForegroundColor Green
    Write-Host "buddy is in $App"
} catch {
    Write-Host ""
    Write-Host "buddy was not installed: $_" -ForegroundColor Red
    Write-Host "You can simply run the installer again. Help: INSTALL.md -> Troubleshooting."
    exit 1
}
