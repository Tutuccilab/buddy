# buddy installer for Windows: double-click install.bat, or  powershell -ExecutionPolicy Bypass -File install.ps1
# Nothing else is needed (no Anaconda, no Git, no administrator rights). macOS / Linux: install.sh (same steps).
#
#   -CPU                      do not install the NVIDIA build of PyTorch
#   -Folder "D:\buddy-app"    where to install (default: buddy-app in your user folder;
#                             the installer offers another drive when that one is nearly full)
#   -NapariBuddyPath "..."    the napari-buddy folder (default: next to this one; downloaded when it is not there)
#
# In a git clone buddy is installed in the clone itself, so changes to the code work at once. Unpacked from a zip it
# is first copied to the buddy-app folder, so the download can be deleted. Running it again updates or repairs.
# 1. pixi (one program, a fixed version) makes the environment with Python and Java (pixi.toml, pixi.lock)
# 2. packaging\finish_install.py installs the Python packages (constraints\windows.txt) and the models

param(
    [switch]$CPU,
    [string]$Folder = "",
    [string]$NapariBuddyPath = ""
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"      # Windows PowerShell downloads very slowly with its progress bar on
$PixiVersion = "0.87.0"
$PixiSha256 = "1228849939ff63824c5747942f3b18afa6d8daca3803eab22e34f7e9a0587420"

function Select-Folder {
    # buddy-app in the user folder, or on another drive when that one is nearly full
    $Default = Join-Path $env:USERPROFILE "buddy-app"
    $NeedGB = 15     # about 7 GB for buddy, and some room for Windows itself
    # an earlier installation: the shortcut in the start menu knows where it is
    $Shell = New-Object -ComObject WScript.Shell
    $Link = Join-Path $Shell.SpecialFolders.Item("Programs") "buddy.lnk"
    if ((Test-Path $Link) -and $Shell.CreateShortcut($Link).TargetPath -match "^(.+)\\buddy\\\.pixi\\") {
        $Installed = $Matches[1]
        if (Test-Path "$Installed\installed-by-buddy.txt") { return $Installed }
    }
    if ((Test-Path $Default) -or $env:BUDDY_NO_PAUSE) { return $Default }
    $Drives = @([IO.DriveInfo]::GetDrives() | Where-Object { $_.DriveType -eq "Fixed" -and $_.IsReady })
    $Home_ = $Drives | Where-Object { $Default.StartsWith($_.Name, "OrdinalIgnoreCase") } | Select-Object -First 1
    if (-not $Home_ -or $Home_.AvailableFreeSpace / 1GB -ge $NeedGB) { return $Default }
    $Best = $Drives | Sort-Object AvailableFreeSpace -Descending | Select-Object -First 1
    if ($Best.Name -eq $Home_.Name -or $Best.AvailableFreeSpace / 1GB -lt $NeedGB) { return $Default }
    $Other = Join-Path $Best.Name "buddy-app"
    Write-Host ("Drive {0} has {1:N0} GB free, drive {2} has {3:N0} GB. buddy needs about 7 GB." -f $Home_.Name, ($Home_.AvailableFreeSpace / 1GB), $Best.Name, ($Best.AvailableFreeSpace / 1GB))
    if ((Read-Host "Install in ${Other}? Press Enter for yes, or type n for $Default") -match "^\s*n") { return $Default }
    return $Other
}

function Wait-Again($Attempt) {     # a dropped connection should not end the installation
    Write-Host "    That did not work; trying again in $(5 * $Attempt) seconds ($($Attempt + 1) of 4)..."
    Start-Sleep -Seconds (5 * $Attempt)
}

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
        # started from an installed copy: repair that one
        if (-not $Folder -and (Test-Path "$(Split-Path $Source)\installed-by-buddy.txt")) { $Folder = Split-Path $Source }
        if (-not $Folder) { $Folder = Select-Folder }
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
        $Url = "https://github.com/prefix-dev/pixi/releases/download/v$PixiVersion/pixi-x86_64-pc-windows-msvc.zip"
        foreach ($Attempt in 1..4) {
            try { Invoke-WebRequest -UseBasicParsing $Url -OutFile $Zip; break }
            catch { if ($Attempt -eq 4) { throw }; Wait-Again $Attempt }
        }
        if ((Get-FileHash $Zip -Algorithm SHA256).Hash -ne $PixiSha256) { Remove-Item $Zip; throw "The download of pixi is damaged; please try again." }
        Expand-Archive $Zip $Tools -Force
        Remove-Item $Zip
    }

    Write-Host "==> Python and Java"
    foreach ($Attempt in 1..4) {     # pixi stops when the connection drops; what it already has is kept
        & $Pixi install --locked --manifest-path "$App\pixi.toml"
        if ($LASTEXITCODE -eq 0) { break }
        if ($Attempt -lt 4) { Wait-Again $Attempt }
    }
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
