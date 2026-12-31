# make_game_package.ps1: the finished game's files for a release (decision D24).
#
# Run it (or double-click make_game_package.bat) in the source folder of an
# install on the launcher's development channel, after "Update now" built the
# newest source: the game needs the disc's executable to be built, so no
# server can do it. It writes into <install folder>\release\<version>\ :
#
#   game-windows.txt                                      the manifest the launcher reads
#   ProtectorOfEarthRecomp-<version>-game-windows.tar.gz  the program
#   keep\ben10_poe.map                                    NOT for the release: the names of the
#                                                         functions, to read a crash report later
#
# The first two go into the GitHub release v<version>, next to the launcher's
# .zip (launcher/src/ready_made.h says how they are used).
#
# It stops when the program is not exactly what the release's source gives:
# another commit, changed files, a commit that is not on GitHub's main, a
# version that is already out. It also stops if the user's folder name is
# anywhere in the program, or a file of the game's disc is among the files.
#
# Windows PowerShell 5.1 (part of Windows) is enough.
param(
    [string]$Source = "",   # the source folder (default: two folders up)
    [string]$Build = "",    # the build folder (default: <Source>\out\build\launcher)
    [string]$Redist = "",   # the folder with msvcp140.dll (default: found in Visual Studio)
    [switch]$SkipOnline     # tests: no question to GitHub
)
$ErrorActionPreference = "Stop"
$ExeName = "ben10_poe.exe"
$DiscSha1 = "ac2ef382635c908680d7d5d6fc7144256d6e7a8d" # SLUS_216.61, USA 1.01 (launcher/src/setup.h)
# The oldest launcher that can install the package. Raise it only when the
# package or the manifest changes in a way older ones cannot handle.
$OldestLauncher = "0.1.3"
$Dlls = @("msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll")

function Stop-Here([string]$why) {
    Write-Host ""
    Write-Host "STOPPED: $why" -ForegroundColor Red
    exit 1
}
trap { Write-Host ""; Write-Host "STOPPED: $($_.Exception.Message)" -ForegroundColor Red; exit 1 }

if (-not $Source) { $Source = Join-Path $PSScriptRoot (Join-Path ".." "..") }
$Source = (Resolve-Path -LiteralPath $Source).Path
if (-not $Build) { $Build = Join-Path (Join-Path (Join-Path $Source "out") "build") "launcher" }
$Install = Split-Path -Parent $Source
$Exe = Join-Path $Build $ExeName
if (-not (Test-Path -LiteralPath $Exe)) { Stop-Here "there is no $Exe. Build the game with the launcher (Development channel) first." }

# ---- The program is this source, and this source is on GitHub -------------
$git = $null
foreach ($c in @((Get-Command git -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source),
                 "$env:ProgramFiles\Git\cmd\git.exe")) {
    if ($c -and (Test-Path -LiteralPath $c)) { $git = $c; break }
}
if (-not $git) { Stop-Here "Git was not found." }
function Git([string[]]$words) {
    # Git writes its progress to stderr, which 5.1 would take for an error.
    $old = $ErrorActionPreference; $ErrorActionPreference = "Continue"
    $out = & $git -C $Source @words 2>$null
    $script:GitCode = $LASTEXITCODE
    $ErrorActionPreference = $old
    return $out
}
# Whether two commits give the same game: documents, the launcher, tests and
# the like left out (the launcher offers no update for those alone, setup.cpp
# checkUpdates()).
function Same-Game([string]$a, [string]$b) {
    $d = Git @("diff", "--name-only", $a, $b, "--", ".", ":(exclude)docs", ":(exclude)*.md", ":(exclude)launcher",
               ":(exclude)assets/fonts", ":(exclude)assets/icons/launcher*", ":(exclude)tests", ":(exclude)tools/report-relay",
               ":(exclude)tools/launcher_icon", ":(exclude).github", ":(exclude)LICENSE")
    return ($GitCode -eq 0) -and (-not $d)
}
$version = (Get-Content -LiteralPath (Join-Path $Source "VERSION.txt") -TotalCount 1).Trim()
if ($version -notmatch '^\d+\.\d+\.\d+$') { Stop-Here "VERSION.txt does not hold a version: $version" }
$commit = "$(Git @('rev-parse', 'HEAD'))".Trim()
if ($commit -notmatch '^[0-9a-f]{40}$') { Stop-Here "$Source is not a git folder." }
$changed = Git @("status", "--porcelain", "--untracked-files=no", "--ignore-submodules=dirty")
if ($changed) { Stop-Here "the source has changed files:`n$($changed -join "`n")" }
$ini = Join-Path $Install "launcher.ini"
$built = ""
if (Test-Path -LiteralPath $ini) {
    foreach ($l in Get-Content -LiteralPath $ini) { if ($l -match '^built\s*=\s*([0-9a-f]{40})') { $built = $Matches[1] } }
}
if ($built -ne $commit) { Stop-Here "the game was built from another commit than the source is at. Press Update now or Build again in the launcher." }
if (-not $SkipOnline) {
    Write-Host "Asking GitHub..."
    $null = Git @("fetch", "--quiet", "origin", "main")
    if ($GitCode -ne 0) { Stop-Here "GitHub did not answer. Check the internet connection." }
    $main = "$(Git @('rev-parse', 'origin/main'))".Trim()
    if (-not (Same-Game $commit $main)) { Stop-Here "GitHub's main has newer changes than this build. Press Update now in the launcher, then run this again." }
    $tags = Git @("ls-remote", "--tags", "origin", "refs/tags/v$version")
    if ($GitCode -ne 0) { Stop-Here "GitHub did not answer. Check the internet connection." }
    if ($tags) {
        $null = Git @("fetch", "--quiet", "--force", "origin", "refs/tags/v${version}:refs/tags/v$version")
        if (-not (Same-Game $commit "v$version")) { Stop-Here "version $version is already out, from another commit. VERSION.txt needs the next version." }
    }
}

# ---- Nothing in it that must not go out ----------------------------------
Write-Host "Checking the program..."
$latin = [Text.Encoding]::GetEncoding(28591) # one character a byte
$text = $latin.GetString([IO.File]::ReadAllBytes($Exe))
$names = @()
foreach ($p in @($env:USERPROFILE, $Install)) { if ($p) { $names += $p; $names += $p.Replace("\", "/") } }
foreach ($n in $names) {
    foreach ($form in @($n, ($n.ToCharArray() -join "`0"))) { # as bytes, and as Windows' 16-bit text
        if ($text.IndexOf($form, [StringComparison]::OrdinalIgnoreCase) -ge 0) { Stop-Here "the program has a folder of this PC in it: $n" }
    }
}
$text = $null

# ---- Microsoft's C++ runtime (its redistributable files) ------------------
if (-not $Redist) {
    # From the compiler CMake used: ...\VC\Tools\Llvm\x64\bin\clang-cl.exe
    $vc = $null
    foreach ($l in Get-Content -LiteralPath (Join-Path $Build "CMakeCache.txt")) {
        if ($l -match '^CMAKE_CXX_COMPILER:[^=]*=(.*[\\/]VC)[\\/]Tools[\\/]') { $vc = $Matches[1] }
    }
    if (-not $vc) { Stop-Here "Visual Studio's folder is not in CMakeCache.txt." }
    $best = [version]"0.0"
    foreach ($d in Get-ChildItem -LiteralPath (Join-Path $vc "Redist\MSVC") -Directory) {
        $v = $d.Name -as [version]
        if ($v -and $v -gt $best) {
            foreach ($crt in Get-ChildItem -Path (Join-Path $d.FullName "x64\Microsoft.VC*.CRT") -Directory -ErrorAction SilentlyContinue) {
                $best = $v; $Redist = $crt.FullName
            }
        }
    }
    if (-not $Redist) { Stop-Here "Visual Studio's redistributable files (VC\Redist\MSVC) were not found." }
}

# ---- The folder that becomes program\ -------------------------------------
$out = Join-Path (Join-Path $Install "release") $version
$stage = Join-Path $out "stage"
if (Test-Path -LiteralPath $out) { Remove-Item -LiteralPath $out -Recurse -Force }
$licenses = Join-Path $stage "licenses"
$null = New-Item -ItemType Directory -Force -Path $licenses
Copy-Item -LiteralPath $Exe -Destination $stage
foreach ($d in $Dlls) {
    $f = Join-Path $Redist $d
    if (-not (Test-Path -LiteralPath $f)) { Stop-Here "$f is missing." }
    Copy-Item -LiteralPath $f -Destination $stage
}
Copy-Item -LiteralPath (Join-Path $Source "LICENSE") -Destination (Join-Path $licenses "LICENSE.txt")
Copy-Item -LiteralPath (Join-Path $Source "CREDITS.md") -Destination $licenses
# The licences of the libraries in the program, from their downloads.
$deps = Join-Path $Build "_deps"
$folders = @(Get-ChildItem -LiteralPath $deps -Directory | Where-Object { $_.Name -like "*-src" })
$granite = Join-Path (Join-Path $deps "parallel_gs-src") "Granite"
if (Test-Path -LiteralPath $granite) { $folders += Get-Item -LiteralPath $granite }
foreach ($d in $folders) {
    foreach ($f in Get-ChildItem -LiteralPath $d.FullName -File | Where-Object { $_.Name -match '^(LICEN[CS]E|COPYING|NOTICE)' }) {
        Copy-Item -LiteralPath $f.FullName -Destination (Join-Path $licenses "$($d.Name -replace '-src$', '')-$($f.Name).txt")
    }
}
@"
Protector of Earth Recomp $version, the finished program.

An unofficial fan port of Ben 10: Protector of Earth (PlayStation 2). Ben 10
and Protector of Earth belong to their owners; this project is not affiliated
with them. The game's files (levels, models, sound) are not here: the launcher
takes them from your own disc.

Source of this version and how to build it from your disc:
https://github.com/zanettevini/ProtectorOfEarth-Recomp/tree/$commit
Licences: the "licenses" folder.
"@ | Set-Content -LiteralPath (Join-Path $stage "README.txt") -Encoding ASCII

# Only what was put there on purpose.
foreach ($f in Get-ChildItem -LiteralPath $stage -Recurse -File) {
    $allowed = ($f.Name -eq $ExeName) -or ($Dlls -contains $f.Name) -or ($f.Extension -in @(".txt", ".md"))
    if (-not $allowed) { Stop-Here "a file that does not belong in the package: $($f.Name)" }
}

# ---- The two files ---------------------------------------------------------
Write-Host "Packing..."
$name = "ProtectorOfEarthRecomp-$version-game-windows.tar.gz"
$archive = Join-Path $out $name
$tar = "$env:SystemRoot\System32\tar.exe"
if (-not (Test-Path -LiteralPath $tar)) { $tar = "tar" }
Push-Location -LiteralPath $out
& $tar -czf $name -C stage .
$tarCode = $LASTEXITCODE
Pop-Location
if ($tarCode -ne 0) { Stop-Here "tar failed ($tarCode)." }
$sha = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
$size = (Get-Item -LiteralPath $archive).Length
@"
# The finished game of this release, for the launcher (launcher/src/ready_made.h).
version = $version
commit = $commit
disc = $DiscSha1
launcher = $OldestLauncher
file = $name
size = $size
sha256 = $sha
"@ | Set-Content -LiteralPath (Join-Path $out "game-windows.txt") -Encoding ASCII
Remove-Item -LiteralPath $stage -Recurse -Force
$map = Join-Path $Build "ben10_poe.map"
if (Test-Path -LiteralPath $map) {
    $keep = Join-Path $out "keep"
    $null = New-Item -ItemType Directory -Force -Path $keep
    Copy-Item -LiteralPath $map -Destination $keep
}

Write-Host ""
Write-Host "Done: version $version, commit $($commit.Substring(0, 7)), $([math]::Round($size / 1MB, 1)) MB" -ForegroundColor Green
Write-Host "Put these two files into the GitHub release v${version}:"
Write-Host "  $(Join-Path $out 'game-windows.txt')"
Write-Host "  $archive"
if (Get-Command explorer.exe -ErrorAction SilentlyContinue) { explorer.exe $out }
