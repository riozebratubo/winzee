<#
.SYNOPSIS
    Builds winzee's release installer, tags the current commit with the version
    and drafts the GitHub release "Winzee <version>" with the installer in it.

.DESCRIPTION
    1. Asks for the version; Enter takes shell\Manifest.json's. The build takes
       its version from shell\ and package\Manifest.json, so for another version
       it offers to set both and commit them -- and README.md's download link
       with them, which names the version twice.
    2. build_package.bat -> out\winzee-<version>-setup.exe.
    3. After a confirmation: tags the commit <version>, pushes the tag to origin
       (the tag only, not the branch), and drafts the release from it. The
       description is the list of commits since the previous version's tag,
       kept in out\winzee-<version>-notes.md.

    It refuses to start when the version already has a tag (here or on origin) or
    a GitHub release or draft. Nothing is tagged or pushed before the build has
    succeeded. If it stops after tagging, delete the tag before running it again:
        git tag -d <version>
        git push origin --delete <version>      (if it was pushed)
    The release stays a draft until it is published on GitHub.

    Needs git, the GitHub CLI (gh, logged in), and what build_package.bat needs.

.EXAMPLE
    .\github_release.bat
    .\github_release.bat -Version 1.4.0 -Clean
#>
param(
    # The version to release (1.4.0). Asked for when not given.
    [string] $Version = '',

    # Clean rebuild.
    [switch] $Clean,

    # Go on with uncommitted changes, which the installer would then contain
    # and the tag would not. Untracked files are not asked about either.
    [switch] $AllowDirty
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$manifests = 'shell\Manifest.json', 'package\Manifest.json'

# Runs a program and throws when it fails; its output is the function's.
function Invoke-Checked([string] $exe, [string[]] $arguments) {
    & $exe @arguments
    if ($LASTEXITCODE) { throw "$exe $($arguments -join ' ') failed ($LASTEXITCODE)" }
}

function Get-ManifestVersion([string] $file) {
    (Get-Content -Raw -LiteralPath (Join-Path $root $file) | ConvertFrom-Json).version
}

# Only the version's text changes: the rest of the file stays as it is.
function Set-ManifestVersion([string] $file, [string] $value) {
    $path = Join-Path $root $file
    $text = [IO.File]::ReadAllText($path)
    $new = ([regex] '("version"\s*:\s*")[^"]*(")').Replace($text, ('${1}' + $value + '${2}'), 1)
    [IO.File]::WriteAllText($path, $new, (New-Object Text.UTF8Encoding $false))
}

# Changes to tracked files stop the release. Untracked files are warned about
# and asked about, each only once (this runs again after the build).
$script:untrackedAccepted = @()
function Assert-CleanTree {
    if ($AllowDirty) { return }
    $status = @(Invoke-Checked git @('status', '--porcelain'))
    $changes = @($status | Where-Object { -not $_.StartsWith('??') })
    $untracked = @($status | Where-Object { $_.StartsWith('??') -and $script:untrackedAccepted -notcontains $_ })
    if ($untracked.Count) {
        Write-Host 'WARNING: untracked files, which the tag will not contain (the build may use them):' -ForegroundColor Yellow
        $untracked | ForEach-Object { Write-Host "  $_" }
    }
    if ($changes.Count) {
        Write-Host 'Uncommitted changes:'
        $changes | ForEach-Object { Write-Host "  $_" }
        throw 'uncommitted changes: the installer would contain them, the tag would not. Commit or stash them (or pass -AllowDirty).'
    }
    if ($untracked.Count) {
        if (-not (Confirm-Step 'Proceed with these untracked files?')) { throw 'stopped: untracked files' }
        $script:untrackedAccepted += $untracked
    }
}

# README.md's download link (.../releases/download/<version>/winzee-<version>-setup.exe):
# the version it names ('' when the link is not there), and the link set to
# another. It stayed at the version before until someone remembered it.
$readme = 'README.md'
$readmeLink = [regex] '(releases/download/)\d+\.\d+\.\d+(/winzee-)\d+\.\d+\.\d+(-setup\.exe)'
function Get-ReadmeVersion {
    $text = [IO.File]::ReadAllText((Join-Path $root $readme))
    $m = ([regex] 'releases/download/(\d+\.\d+\.\d+)/winzee-(\d+\.\d+\.\d+)-setup\.exe').Match($text)
    if (-not $m.Success) { return '' }
    # The two must agree: a link half set counts as another version.
    if ($m.Groups[1].Value -ne $m.Groups[2].Value) { return "$($m.Groups[1].Value)/$($m.Groups[2].Value)" }
    return $m.Groups[1].Value
}

# Only the link changes: the rest of the file, its line ends too, stays as it is.
function Set-ReadmeVersion([string] $value) {
    $path = Join-Path $root $readme
    $text = [IO.File]::ReadAllText($path)
    $new = $readmeLink.Replace($text, ('${1}' + $value + '${2}' + $value + '${3}'))
    [IO.File]::WriteAllText($path, $new, (New-Object Text.UTF8Encoding $false))
}

function Confirm-Step([string] $question) {
    return (Read-Host "$question [y/N]") -match '^\s*y(es)?\s*$'
}

$savedEncoding = [Console]::OutputEncoding
Push-Location -LiteralPath $root
try {
    # git writes UTF-8; Windows PowerShell would read it in the console's code page.
    [Console]::OutputEncoding = New-Object Text.UTF8Encoding $false

    foreach ($tool in 'git', 'gh') {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool is not on the path" }
    }

    # --- The version ---
    if (-not $Version) {
        $default = Get-ManifestVersion $manifests[0]
        $Version = Read-Host "Version to release [$default]"
        if (-not $Version.Trim()) { $Version = $default }
    }
    $Version = $Version.Trim()
    if ($Version -notmatch '^\d+\.\d+\.\d+$') { throw "'$Version' is not a version like 1.4.0" }

    # --- Checks, all before the long build ---
    # A version is released once: no tag (here or on origin) and no release or draft.
    Invoke-Checked git @('fetch', '--tags', 'origin')
    $tagged = & git rev-parse -q --verify "refs/tags/$Version^{commit}"
    $releases = (Invoke-Checked gh @('release', 'list', '--limit', '1000', '--json', 'tagName')) | Out-String | ConvertFrom-Json
    $released = @($releases | ForEach-Object { $_.tagName }) -contains $Version
    if ($tagged -or $released) {
        $found = @()
        if ($tagged) { $found += "a tag (on $tagged)" }
        if ($released) { $found += 'a GitHub release or draft' }
        throw "$Version already has $($found -join ' and '): not started. Pick another version, or delete what is there first."
    }
    Assert-CleanTree

    $toSet = @($manifests | Where-Object { (Get-ManifestVersion $_) -ne $Version })
    # README.md's download link too (no link there: nothing to set).
    $readmeNow = Get-ReadmeVersion
    $readmeOff = $readmeNow -and $readmeNow -ne $Version
    if ($toSet.Count -or $readmeOff) {
        $names = @($toSet)
        if ($readmeOff) { $names += "$readme (its download link: $readmeNow)" }
        Write-Host "Not $Version yet: $($names -join ', ')"
        if (-not (Confirm-Step "Set the version to $Version there and commit it?")) {
            if ($toSet.Count) { throw 'stopped: the build takes its version from the manifests' }
            throw "stopped: $readme would still offer $readmeNow"
        }
        foreach ($file in $toSet) { Set-ManifestVersion $file $Version }
        $files = @($toSet)
        if ($readmeOff) {
            Set-ReadmeVersion $Version
            $files += $readme
        }
        Invoke-Checked git (@('commit', '-m', "chore: version $Version", '--') + $files)
    }
    $commit = Invoke-Checked git @('rev-parse', 'HEAD')

    # --- Build and pack ---
    $buildArgs = @()
    if ($Clean) { $buildArgs += 'clean' }
    & (Join-Path $root 'build_package.bat') @buildArgs
    if ($LASTEXITCODE) { throw "build_package failed ($LASTEXITCODE): nothing was tagged" }
    $setup = Join-Path $root "out\winzee-$Version-setup.exe"
    if (-not (Test-Path -LiteralPath $setup)) { throw "the build left no $setup" }

    # The build takes a while: still the same source?
    if ((Invoke-Checked git @('rev-parse', 'HEAD')) -ne $commit) {
        throw 'HEAD moved during the build: nothing was tagged. Run this again.'
    }
    Assert-CleanTree

    # --- The description: the commits since the previous version's tag ---
    $previous = Invoke-Checked git @('tag', '--merged', $commit) |
        Where-Object { $_ -match '^\d+\.\d+\.\d+$' -and [version] $_ -lt [version] $Version } |
        Sort-Object { [version] $_ } -Descending | Select-Object -First 1
    $range = if ($previous) { "$previous..$commit" } else { $commit }
    $commits = @(Invoke-Checked git @('log', '--no-decorate', '--format=- %s (%h)', $range))
    $notes = Join-Path $root "out\winzee-$Version-notes.md"
    [IO.File]::WriteAllText($notes, (($commits -join "`n") + "`n"), (New-Object Text.UTF8Encoding $false))

    # --- Tag, push, draft ---
    Write-Host ''
    Write-Host "=== Winzee $Version ==="
    Write-Host "commit      $commit"
    Write-Host "installer   $setup"
    Write-Host "commits     $(if ($previous) { "since $previous" } else { 'all: no earlier version tag' })"
    $commits | ForEach-Object { Write-Host "  $_" }
    Write-Host ''
    if (-not (Confirm-Step "Tag this commit $Version, push the tag to origin and draft the release?")) {
        Write-Host 'Stopped: nothing was tagged or pushed. The installer is built.'
        exit 1
    }

    Invoke-Checked git @('tag', $Version, $commit)
    Invoke-Checked git @('push', 'origin', "refs/tags/$Version")
    Invoke-Checked gh @('release', 'create', $Version, $setup, '--draft', '--verify-tag',
                        '--title', "Winzee $Version", '--notes-file', $notes)

    Write-Host ''
    Write-Host "Winzee $Version is drafted: review it on GitHub and publish it there."
    if (-not @(Invoke-Checked git @('branch', '-r', '--contains', $commit)).Count) {
        Write-Host 'Only the tag was pushed: the branch still has commits to push.'
    }
} catch {
    Write-Host ''
    Write-Host "ERROR: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
} finally {
    [Console]::OutputEncoding = $savedEncoding
    Pop-Location
}
