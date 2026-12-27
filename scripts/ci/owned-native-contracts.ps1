#requires -Version 7.2
# Windows x86 checks for owned components only. No launcher build or test discovery.
[CmdletBinding()]
param([switch]$ColdHostLifecycleOnly, [switch]$IsolatedLauncherDiagnosticOnly)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false  # Propagate the original exit code below.
if (-not $IsWindows) { throw 'The owned native contracts require a Windows runner.' }

function Invoke-Checked([string]$Stage, [string]$Program, [string[]]$Arguments) {
    Write-Host "[$Stage]"
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) {
        $code = $LASTEXITCODE
        [Console]::Error.WriteLine("[$Stage] exited with code $code")
        exit $code
    }
}

$repo = (Get-Item -LiteralPath (Join-Path $PSScriptRoot '../..')).FullName
$src = Join-Path $repo 'windows/native-source'
if ($ColdHostLifecycleOnly -and $IsolatedLauncherDiagnosticOnly) { throw 'Select only one isolated fixture.' }
if (!$ColdHostLifecycleOnly -and !$IsolatedLauncherDiagnosticOnly) {
    $receiver = (Get-Item -LiteralPath (Join-Path $repo 'scripts/owned-exam-log-receiver.mjs')).FullName
    $node = (Get-Command node.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
}
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
if (-not $vs) { throw 'Visual Studio with the MSVC x86/x64 tools and Windows SDK is required.' }
& (Join-Path $vs 'Common7/Tools/Launch-VsDevShell.ps1') -VsInstallationPath $vs -Arch x86 -HostArch amd64 -SkipAutomaticLocation
if ($env:VSCMD_ARG_TGT_ARCH -ne 'x86') { throw 'Failed to initialize MSVC for x86.' }
$cl = (Get-Command cl.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source

function Build-OwnedFixture([string]$Name, [string[]]$Units, [string[]]$ExtraLink = @(), [string[]]$ExtraCompile = @()) {
    $sources = @($Units | ForEach-Object { (Get-Item -LiteralPath (Join-Path $src $_)).FullName })
    $flags = @('/nologo', '/TC', '/utf-8', '/DUNICODE', '/D_UNICODE', '/O1', '/Gy', '/MT', "/Fe:$Name.exe")
    Invoke-Checked "compile $Name (x86)" $cl ($flags + $ExtraCompile + $sources + @(
        '/link', '/INCREMENTAL:NO', '/OPT:REF', '/MACHINE:X86', 'user32.lib', 'gdi32.lib',
        # home.c always includes the local practice WebView2 surface, so every
        # fixture that compiles home.c needs the COM import libraries.
        'ole32.lib', 'oleaut32.lib', 'uuid.lib'
    ) + $ExtraLink)
}

$tempRoot = (Get-Item -LiteralPath ([IO.Path]::GetTempPath())).FullName.TrimEnd('\')
$name = 'cx-owned-native-' + [Guid]::NewGuid().ToString('N')
$scratch = New-Item -ItemType Directory -Path (Join-Path $tempRoot $name)
$previousDirectory = [Environment]::CurrentDirectory
$passed = $false
Push-Location -LiteralPath $scratch.FullName
try {
    if ($IsolatedLauncherDiagnosticOnly) {
        Build-OwnedFixture 'owned-launcher-diagnostic' @('tests/owned-exam-launcher-diagnostic-tests.c', 'json.c') @() @('/DCX_OWNED_ISOLATED_LAUNCHER_TEST')
        Invoke-Checked 'isolated owned launcher diagnostic (WinHTTP I/O substituted)' (Join-Path $scratch.FullName 'owned-launcher-diagnostic.exe') @()
        $passed = $true
        return
    }

    # home-tests.c includes home.c, whose in-memory run log uses the real audit module.
    # The cold-start test substitutes quota, and the lease-end test includes script-lease.c itself.
    $homeCommon = @('memory.c', 'json.c', 'options.c', 'config-store.c', 'adapter-account.c', 'audit.c')
    $homeDependencies = $homeCommon + @('device-quota.c', 'script-lease.c')
    $homeTests = @('tests/home-tests.c') + $homeDependencies
    $coldSources = @('tests/home-tests.c', 'tests/owned-cold-host-quota.c', 'script-lease.c') + $homeCommon
    Build-OwnedFixture 'owned-cold-host-lifecycle' $coldSources @(
        '/NODEFAULTLIB', '/SUBSYSTEM:CONSOLE', '/ENTRY:HomeOwnedColdHostLifecycleMain', 'kernel32.lib', 'shell32.lib', 'comdlg32.lib',
        'advapi32.lib', 'ws2_32.lib', 'iphlpapi.lib', 'ole32.lib', 'oleaut32.lib', 'uuid.lib', 'user32.lib', 'gdi32.lib') @('/GS-', '/Gs9999999', '/Zl', '/DCX_OWNED_COLD_HOST_LIFECYCLE')
    $coldHost = Join-Path $scratch.FullName 'owned-cold-host-lifecycle.exe'
    $coldProfile = New-Item -ItemType Directory -Path (Join-Path $scratch.FullName 'owned-cold-host')
    Push-Location -LiteralPath $coldProfile.FullName
    try {
        Invoke-Checked 'owned host first admission and browser instance' $coldHost @('--seed')
        Invoke-Checked 'owned host cold identity and exact zero on HWND exit' $coldHost @('--cold-close')
    } finally { Pop-Location }
    if ($ColdHostLifecycleOnly) {
        $passed = $true
        Write-Host 'PASS: owned cold host lifecycle ran in two Windows x86 processes.'
        return
    }

    Build-OwnedFixture 'owned-quota' @('tests/owned-device-quota-tests.c', 'device-quota.c', 'config-store.c', 'json.c')
    Invoke-Checked 'device quota' (Join-Path $scratch.FullName 'owned-quota.exe') @()

    Build-OwnedFixture 'owned-device-admission' @('tests/owned-device-admission-tests.c', 'device-quota.c', 'config-store.c', 'json.c')
    $admission = Join-Path $scratch.FullName 'owned-device-admission.exe'
    Invoke-Checked 'ordinary host current candidate consent' $admission @('--consent-gate')
    Invoke-Checked 'ordinary host admission receipt contract' $admission @()
    Invoke-Checked 'ordinary host admission lost receipt before exit' $admission @('--stage-exit')
    Invoke-Checked 'ordinary host admission cold recovery' $admission @('--reopen')
    Invoke-Checked 'D04 admission lost receipt' $admission @('--d04-stage-exit')
    Invoke-Checked 'D04 admission same pair after restart' $admission @('--d04-reopen')
    Invoke-Checked 'D04 explicit conflicts durably stop rotation' $admission @('--d04-stage-stop')
    Invoke-Checked 'D04 stopped marker never posts after restart' $admission @('--d04-reopen-stop')

    Build-OwnedFixture 'ordinary-result-only' @('tests/ordinary-channel-tests.c') @('shell32.lib', 'advapi32.lib')
    Invoke-Checked 'ordinary result-only Win32 runtime' (Join-Path $scratch.FullName 'ordinary-result-only.exe') @()

    Build-OwnedFixture 'ordinary-agreement-backoff' (@('tests/owned-native-host-agreement-tests.c') + $homeDependencies) @(
        '/NODEFAULTLIB', '/SUBSYSTEM:CONSOLE', '/ENTRY:HomeOwnedAgreementBackoffMain', 'kernel32.lib', 'shell32.lib',
        'comdlg32.lib', 'advapi32.lib', 'ws2_32.lib', 'iphlpapi.lib', 'version.lib',
        'ole32.lib', 'oleaut32.lib', 'uuid.lib', 'user32.lib', 'gdi32.lib') @('/GS-', '/Gs9999999', '/Zl')
    Invoke-Checked 'ordinary agreement read and disk backoff' (Join-Path $scratch.FullName 'ordinary-agreement-backoff.exe') @()

    Build-OwnedFixture 'owned-lease-end' (@('tests/owned-native-lease-end.c', 'device-quota.c') + $homeCommon) @(
        '/NODEFAULTLIB', '/SUBSYSTEM:CONSOLE', '/ENTRY:OwnedLeaseEndMain', 'kernel32.lib', 'shell32.lib',
        'comdlg32.lib', 'advapi32.lib', 'ws2_32.lib', 'iphlpapi.lib', 'version.lib') @('/GS-', '/Gs9999999', '/Zl')
    Invoke-Checked 'owned lease end, visible normal exit and timeout fallback' (Join-Path $scratch.FullName 'owned-lease-end.exe') @()

    Build-OwnedFixture 'ordinary-receipts' @('tests/ordinary-receipts-tests.c', 'memory.c', 'json.c') @(
        '/NODEFAULTLIB', '/SUBSYSTEM:CONSOLE', '/ENTRY:OrdinaryReceiptsTestMain', 'kernel32.lib', 'advapi32.lib', 'shell32.lib'
    ) @('/GS-', '/Gs9999999', '/Zl')
    Invoke-Checked 'ordinary native diagnostic cold replay' (Join-Path $scratch.FullName 'ordinary-receipts.exe') @()

    Build-OwnedFixture 'ordinary-exit-diagnostic' $homeTests @(
        '/NODEFAULTLIB', '/SUBSYSTEM:CONSOLE', '/ENTRY:HomeExitDiagnosticTestMain', 'kernel32.lib',
        'shell32.lib', 'comdlg32.lib', 'advapi32.lib', 'ws2_32.lib', 'iphlpapi.lib', 'version.lib',
        'ole32.lib', 'oleaut32.lib', 'uuid.lib', 'user32.lib', 'gdi32.lib') @('/GS-', '/Gs9999999', '/Zl')
    Invoke-Checked 'ordinary HWND exit cancels held diagnostic without losing pending bytes' (Join-Path $scratch.FullName 'ordinary-exit-diagnostic.exe') @()

    foreach ($fixture in @(
        @{ Name = 'ordinary-ready-retry'; Entry = 'HomeReadyUnknownTestMain' }
        @{ Name = 'exam-diagnostic-script'; Entry = 'HomeExamDiagnosticTestMain' }
    )) {
        Build-OwnedFixture $fixture.Name $homeTests @(
            '/NODEFAULTLIB', '/SUBSYSTEM:CONSOLE', ('/ENTRY:' + $fixture.Entry), 'kernel32.lib', 'shell32.lib',
            'comdlg32.lib', 'advapi32.lib', 'ws2_32.lib', 'iphlpapi.lib', 'version.lib',
            'ole32.lib', 'oleaut32.lib', 'uuid.lib', 'user32.lib', 'gdi32.lib'
        ) @('/GS-', '/Gs9999999', '/Zl')
        Invoke-Checked $fixture.Name (Join-Path $scratch.FullName ($fixture.Name + '.exe')) @()
    }

    $pinWriter = Join-Path $src 'write-native-d04-pin.ps1'
    $pinHeader = Join-Path $scratch.FullName 'ordinary-d04.generated.h'
    $oldPin = [Environment]::GetEnvironmentVariable('D04_PROVIDER_ORIGIN')
    try {
        foreach ($badPin in @('http://fixture.invalid', 'https://fixture.invalid/path', 'https://fixture.invalid:443', 'https://*.invalid')) {
            $env:D04_PROVIDER_ORIGIN = $badPin
            $rejected = $false
            try { & $pinWriter -OutputPath $pinHeader } catch { $rejected = $true }
            if (-not $rejected) { throw 'Noncanonical D04 origin accepted by the build.' }
        }
        foreach ($value in @('https://fixture.invalid:8443', '')) {
            $env:D04_PROVIDER_ORIGIN = $value
            & $pinWriter -OutputPath $pinHeader
            if ([IO.File]::ReadAllText($pinHeader).Trim() -cne ('#define CX_D04_PROVIDER_ORIGIN L"' + $value + '"')) {
                throw 'Native D04 pin was not freshly generated.'
            }
            Build-OwnedFixture 'ordinary-d04-transport' @('tests/owned-native-d04-transport.c', 'memory.c', 'json.c') @(
                '/NODEFAULTLIB', '/SUBSYSTEM:CONSOLE', '/ENTRY:OwnedD04TransportMain', 'kernel32.lib'
            ) @('/GS-', '/Gs9999999', '/Zl', ('/FI' + $pinHeader))
            Invoke-Checked 'ordinary D04 origin and exact WinHTTP routes' (Join-Path $scratch.FullName 'ordinary-d04-transport.exe') @()
        }
    } finally { $env:D04_PROVIDER_ORIGIN = $oldPin }
    Build-OwnedFixture 'ordinary-d04-inspection' (@('tests/owned-native-d04-inspection.c') + $homeDependencies) @(
        '/NODEFAULTLIB', '/SUBSYSTEM:CONSOLE', '/ENTRY:OwnedD04InspectionMain', 'kernel32.lib', 'shell32.lib',
        'comdlg32.lib', 'advapi32.lib', 'ws2_32.lib', 'iphlpapi.lib', 'version.lib') @('/GS-', '/Gs9999999', '/Zl')
    Invoke-Checked 'ordinary D04 bounded observation and actor fence' (Join-Path $scratch.FullName 'ordinary-d04-inspection.exe') @()

    # The picker sees only files in its private fixture. The exercise server
    # binds loopback, uses the real static page and never contacts a provider.
    Build-OwnedFixture 'practice-picker' @('tests/practice-picker-tests.c') @('shell32.lib', 'comdlg32.lib')
    Invoke-Checked 'owned installation chooser and scan cancellation' (Join-Path $scratch.FullName 'practice-picker.exe') @()
    $practiceHtml = (Get-Item -LiteralPath (Join-Path $repo 'windows/share-file/practice.html')).FullName.Replace('\', '\\')
    $practiceRc = Join-Path $scratch.FullName 'practice.rc'
    $practiceRes = Join-Path $scratch.FullName 'practice.res'
    @('#include "resource.h"', ('CX_RESOURCE_PRACTICE_PAGE RCDATA "' + $practiceHtml + '"')) |
        Set-Content -LiteralPath $practiceRc -Encoding Unicode
    $rc = (Get-Command rc.exe -CommandType Application -ErrorAction Stop).Source
    Invoke-Checked 'embed the exercise page' $rc @('/nologo', ('/i' + $src), ('/fo' + $practiceRes), $practiceRc)
    Build-OwnedFixture 'practice-page' @('tests/practice-page-tests.c') @('ws2_32.lib', $practiceRes)
    Invoke-Checked 'offline and linked practice page' (Join-Path $scratch.FullName 'practice-page.exe') @()

    Build-OwnedFixture 'ordinary-home-layout' $homeTests @(
        '/NODEFAULTLIB', '/SUBSYSTEM:CONSOLE', '/ENTRY:OrdinaryHomeLayoutMain', 'kernel32.lib', 'shell32.lib', 'comdlg32.lib',
        'advapi32.lib', 'ws2_32.lib', 'iphlpapi.lib', 'ole32.lib', 'oleaut32.lib', 'uuid.lib',
        'user32.lib', 'gdi32.lib') @('/GS-', '/Gs9999999', '/Zl')
    $previousHomeDpi = $env:CXPLUS_NATIVE_UI_DPI
    try {
        foreach ($dpi in @(96, 192)) {
            $env:CXPLUS_NATIVE_UI_DPI = "$dpi"
            Invoke-Checked "ordinary HWND reflow and legacy settings ($dpi layout DPI)" (Join-Path $scratch.FullName 'ordinary-home-layout.exe') @()
        }
    } finally { $env:CXPLUS_NATIVE_UI_DPI = $previousHomeDpi }

    # The local shortcut fixture records launch requests. Keep asset lookup
    # real but embed only inert comments, never release scripts or binaries.
    $shortcutRc = Join-Path $scratch.FullName 'shortcut.rc'
    $shortcutRes = Join-Path $scratch.FullName 'shortcut.res'
    @(
        '#include "resource.h"'
        'CX_RESOURCE_BOOTSTRAP RCDATA BEGIN "/* fixture */" END'
        'CX_RESOURCE_BUNDLE RCDATA BEGIN "/* fixture */" END'
        'CX_RESOURCE_TRAMPOLINE RCDATA BEGIN "/* fixture */" END'
        'CX_RESOURCE_SWAL_STYLE RCDATA BEGIN "/* fixture */" END'
    ) | Set-Content -LiteralPath $shortcutRc -Encoding Unicode
    Invoke-Checked 'embed inert shortcut test resources' $rc @('/nologo', ('/i' + $src), ('/fo' + $shortcutRes), $shortcutRc)
    Build-OwnedFixture 'owned-read-only-script-url' @(
        'tests/elevation-host-tests.c', 'net.c', 'process.c', 'discovery.c', 'options.c',
        'assets.c', 'selection.c', 'session.c', 'audit.c', 'config-store.c', 'diagnostics.c',
        'elevation.c', 'dpi.c', 'silent.c', 'purge.c', 'wipe.c', 'browser-extension.c',
        'browser-session.c', 'adapter-account.c', 'account-window.c', 'home.c', 'device-quota.c',
        'script-lease.c', 'json.c', 'memory.c'
    ) @($shortcutRes, '/NODEFAULTLIB', '/SUBSYSTEM:CONSOLE', '/ENTRY:ElevationScriptInputTestMain', 'kernel32.lib', 'ole32.lib', 'oleaut32.lib', 'uuid.lib',
        'shell32.lib', 'comdlg32.lib', 'ws2_32.lib', 'advapi32.lib', 'iphlpapi.lib', 'version.lib'
    ) @('/GS-', '/Gs9999999', '/Zl')
    Invoke-Checked 'read-only script URL and local shortcuts (private roots and recorded open requests)' (Join-Path $scratch.FullName 'owned-read-only-script-url.exe') @()
    Invoke-Checked 'six no-argument Windows shortcuts (owned argv probe)' $node @('--test', (Join-Path $repo 'scripts/windows-client-shortcuts.test.mjs'))
    Build-OwnedFixture 'local-client-picker' @(
        'tests/selection-tests.c', 'memory.c', 'process.c', 'discovery.c', 'selection.c', 'assets.c'
    ) @('/NODEFAULTLIB', '/SUBSYSTEM:CONSOLE', '/ENTRY:SelectionTestMain', 'kernel32.lib', 'shell32.lib',
        'comdlg32.lib', 'advapi32.lib', 'ws2_32.lib', 'iphlpapi.lib', 'version.lib') @('/GS-', '/Gs9999999', '/Zl')
    $picker = Join-Path $scratch.FullName 'local-client-picker.exe'
    $sampleClient = Join-Path $scratch.FullName 'CXExam.exe'
    Copy-Item -LiteralPath $picker -Destination $sampleClient
    Invoke-Checked 'ordinary local chooser (confirm, cancel and request a scan)' $picker @('--local-picker', $sampleClient)

    if ($env:GITHUB_ACTIONS -ceq 'true') {
        if ($env:RUNNER_OS -cne 'Windows' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted') {
            throw 'Real ordinary browser contracts require the disposable hosted Windows runner.'
        }
        Push-Location -LiteralPath $repo
        $oldCwd = [Environment]::CurrentDirectory
        try {
            [Environment]::CurrentDirectory = $repo
            Invoke-Checked 'build the shared browser extension for the signed package fixture' $node @('build.mjs')
        } finally {
            [Environment]::CurrentDirectory = $oldCwd
            Pop-Location
        }

        Build-OwnedFixture 'ordinary-browser' @('tests/ordinary-browser-tests.c', 'browser-extension.c', 'json.c') @(
            'shell32.lib', 'advapi32.lib'
        )
        Build-OwnedFixture 'native-parameter-export' @('tests/native-parameter-export-tests.c', 'options.c', 'config-store.c', 'json.c') @(
            'shell32.lib', 'advapi32.lib'
        )
        Push-Location -LiteralPath $repo
        try {
            [Environment]::CurrentDirectory = $repo
            Invoke-Checked 'real ordinary Chrome and Edge result-only native channel' $node @(
                'scripts/ci/ordinary-native-browser.mjs', (Join-Path $scratch.FullName 'ordinary-browser.exe')
            )
            Invoke-Checked 'real Chrome first device admission and storage' $node @('--test', 'scripts/device-identity-persistence.browser.test.mjs')
            $oldParameterParser = $env:CX_NATIVE_PARAMETER_PARSER_EXE
            try {
                $env:CX_NATIVE_PARAMETER_PARSER_EXE = Join-Path $scratch.FullName 'native-parameter-export.exe'
                Invoke-Checked 'native-only offline export through the actual Win32 parser' $node @('--test', 'scripts/windows-parameter-generator.test.mjs')
            } finally { $env:CX_NATIVE_PARAMETER_PARSER_EXE = $oldParameterParser }
        } finally {
            [Environment]::CurrentDirectory = $oldCwd
            Pop-Location
        }
    }

    Build-OwnedFixture 'owned-authority' @('tests/owned-script-authority-tests.c')
    Invoke-Checked 'authorization callback stub' (Join-Path $scratch.FullName 'owned-authority.exe') @()

    Build-OwnedFixture 'owned-receipt' @('tests/owned-exam-log-tests.c', 'json.c')
    Invoke-Checked 'Win32 exam receipt protocol and secure HTTP flags (no network)' $node @($receiver, (Join-Path $scratch.FullName 'owned-receipt.exe'))

    Build-OwnedFixture 'owned-exam-agreement-wire' @('tests/owned-exam-agreement-wire-tests.c', 'json.c')
    Invoke-Checked 'Win32 first-party agreement transport (no network)' (Join-Path $scratch.FullName 'owned-exam-agreement-wire.exe') @()
    Build-OwnedFixture 'owned-consent-product' @('tests/owned-exam-consent-product-tests.c', 'json.c')
    Invoke-Checked 'Win32 explicit standalone diagnostic consent controller (no network or target process)' (Join-Path $scratch.FullName 'owned-consent-product.exe') @()
    Build-OwnedFixture 'owned-consent-view' @('tests/owned-exam-consent-view-tests.c')
    Invoke-Checked 'Win32 owned diagnostic notice dialog (offscreen)' (Join-Path $scratch.FullName 'owned-consent-view.exe') @()

    Build-OwnedFixture 'silent-entry-tests' @(
        'tests/silent-entry-tests.c', 'net.c', 'process.c', 'discovery.c', 'options.c', 'assets.c',
        'selection.c', 'session.c', 'audit.c', 'config-store.c', 'diagnostics.c', 'elevation.c',
        'dpi.c', 'silent.c', 'purge.c', 'wipe.c', 'browser-extension.c', 'browser-session.c',
        'adapter-account.c', 'account-window.c', 'device-quota.c', 'script-lease.c', 'json.c', 'memory.c'
    ) @('/SUBSYSTEM:WINDOWS', '/ENTRY:SilentEntryTestMain', 'kernel32.lib', 'ole32.lib', 'oleaut32.lib', 'uuid.lib', 'shell32.lib', 'comdlg32.lib', 'ws2_32.lib',
        'advapi32.lib', 'iphlpapi.lib', 'version.lib')
    $previousSilentEntry = $env:CX_NATIVE_SILENT_ENTRY_EXE
    try {
        $env:CX_NATIVE_SILENT_ENTRY_EXE = Join-Path $scratch.FullName 'silent-entry-tests.exe'
        Push-Location -LiteralPath $repo
        try { Invoke-Checked 'real silent CMD and actual HWND lifecycle' $node @('--test', 'scripts/windows-native-silent-entry.test.mjs') }
        finally { Pop-Location }
    } finally { $env:CX_NATIVE_SILENT_ENTRY_EXE = $previousSilentEntry }
    $passed = $true
} finally {
    Pop-Location
    [Environment]::CurrentDirectory = $previousDirectory
    try {
        $actual = Get-Item -LiteralPath $scratch.FullName
        if ($actual.Parent.FullName -ne $tempRoot -or $actual.Name -ne $name -or
            ($actual.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Refusing to remove an unexpected scratch directory: $($actual.FullName)"
        }
        for ($attempt = 1; ; $attempt++) {
            try { Remove-Item -LiteralPath $actual.FullName -Recurse -Force; break }
            catch [IO.IOException] {
                if ($attempt -eq 5) { throw }
                Start-Sleep -Milliseconds 200
            }
        }
    } catch {
        if ($passed) { throw }
        # A cleanup error must not replace the failed compiler/fixture's status.
        [Console]::Error.WriteLine("Scratch cleanup: $_")
    }
}
Write-Host 'PASS: owned native contracts and real silent-entry lifecycle ran on Windows x86.'
