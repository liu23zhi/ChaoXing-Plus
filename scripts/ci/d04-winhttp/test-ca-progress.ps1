#requires -Version 7.4
# The default test uses only fake process output; actual trust is hosted-only.
[CmdletBinding()]
param([switch]$HostedImport)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (!$IsWindows) { throw 'The CA-progress fixture requires Windows.' }
if ($HostedImport -and ($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_OS -cne 'Windows' -or
        $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or !$env:RUNNER_TEMP)) {
    throw 'The synthetic import requires an ephemeral GitHub-hosted Windows job.'
}

# Execute only the actual first-party process helpers and, upon explicit
# hosted request, the import block. Never invoke the orchestrator or WSL.
$runner = Join-Path $PSScriptRoot 'run-hosted.ps1'
$tokens = $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($runner, [ref]$tokens, [ref]$errors)
if ($errors) { throw 'The hosted runner must parse.' }
$functions = @($ast.EndBlock.Statements | Where-Object {
    $_ -is [Management.Automation.Language.FunctionDefinitionAst] -and
    $_.Name -cin @('Start-Step', 'Stop-Step', 'Wait-Step', 'Write-CaProgress')
})
if (@($functions | Where-Object { $_.Name -cin @('Start-Step', 'Stop-Step', 'Wait-Step') }).Count -ne 3) {
    throw 'The original process helper definitions are required.'
}
. ([scriptblock]::Create(($functions | ForEach-Object { $_.Extent.Text }) -join [Environment]::NewLine))
$dir = Join-Path $(if ($HostedImport) { $env:RUNNER_TEMP } else { [IO.Path]::GetTempPath() }) ('d04-ca-' + [guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory -Path $dir)
$pwsh = Join-Path $PSHOME 'pwsh.exe'
$name = 'trust public CA for current test user'
$nativeLabels = @()
try {
    $fake = @'
[Console]::Out.WriteLine('D04_CA_PROGRESS=cert_digest_begin')
[Console]::Out.WriteLine('D04_CA_PROGRESS=cert_digest_end')
[Console]::Out.WriteLine('D04_CA_PROGRESS=store_open_begin')
[Console]::Out.WriteLine('D04_CA_PROGRESS=store_open_end EXTRA_NOT_A_MARKER')
[Console]::Out.WriteLine('NOT_A_MARKER_NOISE')
[Console]::Error.WriteLine('D04_CA_PROGRESS=cryptui_import_end')
[Console]::Out.Flush()
Start-Sleep -Seconds 60
'@
    $step = Start-Step $pwsh @('-NoProfile','-NonInteractive','-Command',$fake)
    try {
        $seen = (& {
            try { [void](Wait-Step $step $name 3) }
            catch { $_.Exception.Message }
        } 6>&1 | Out-String)
        $expected = @(
            'D04_CA_PROGRESS=cert_digest_begin'
            'D04_CA_PROGRESS=cert_digest_end'
            'D04_CA_PROGRESS=store_open_begin'
            "$name timed out after 3s."
        )
        $actual = @($seen.Trim() -split '\r?\n')
        if (($actual -join '|') -cne ($expected -join '|') -or !$step.Process.HasExited) {
            throw 'Timed-out fake child must be killed and report only exact allowlisted stdout markers and the original deadline.'
        }
        Write-Host 'D04 fake timeout: process terminated, only allowlisted stdout markers and original deadline observed.'
    } finally { $step.Process.Dispose() }

    foreach ($status in @(0, 13)) {
        $quick = "[Console]::Out.WriteLine('D04_CA_PROGRESS=cert_digest_begin'); exit $status"
        $done = Start-Step $pwsh @('-NoProfile','-NonInteractive','-Command',$quick)
        try {
            $observed = (& {
                try { [void](Wait-Step $done $name 6) }
                catch { $_.Exception.Message }
            } 6>&1 | Out-String).Trim()
            $expected = if ($status -eq 0) { '' } else { "$name exited $status." }
            if ($observed -cne $expected) { throw 'Completed child must keep its previous outcome without timeout markers.' }
        } finally { $done.Process.Dispose() }
    }
    Write-Host 'D04 fake completion: success/rejection behavior unchanged; no timeout markers emitted.'

    if ($HostedImport) {
        $assignment = @($ast.EndBlock.Statements | Where-Object {
            $_ -is [Management.Automation.Language.AssignmentStatementAst] -and
            $_.Left -is [Management.Automation.Language.VariableExpressionAst] -and
            $_.Left.VariablePath.UserPath -ceq 'importPublicCa'
        })
        if ($assignment.Count -ne 1) { throw 'Expected the exact current-user import block from the hosted runner.' }
        . ([scriptblock]::Create($assignment[0].Extent.Text))
        $public = Join-Path $dir 'synthetic-ca.cer'
        $key = [Security.Cryptography.RSA]::Create(2048)
        $issuer = $null
        try {
            $caRequest = [Security.Cryptography.X509Certificates.CertificateRequest]::new(
                ('CN=CX D04 diagnostics ' + [guid]::NewGuid().ToString('N')), $key,
                [Security.Cryptography.HashAlgorithmName]::SHA256, [Security.Cryptography.RSASignaturePadding]::Pkcs1)
            $caRequest.CertificateExtensions.Add([Security.Cryptography.X509Certificates.X509BasicConstraintsExtension]::new($true, $true, 0, $true))
            $caRequest.CertificateExtensions.Add([Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new(
                [Security.Cryptography.X509Certificates.X509KeyUsageFlags]::KeyCertSign, $true))
            $now = [DateTimeOffset]::UtcNow
            $issuer = $caRequest.CreateSelfSigned($now.AddMinutes(-5), $now.AddHours(1))
            [IO.File]::WriteAllBytes($public, $issuer.RawData)
            $thumb = $issuer.Thumbprint
            $sha256 = $issuer.GetCertHashString([Security.Cryptography.HashAlgorithmName]::SHA256)
        } finally {
            if ($issuer) { $issuer.Dispose() }
            $key.Dispose()
        }
        if ($thumb -cnotmatch '^[0-9A-F]{40}$' -or $sha256 -cnotmatch '^[0-9A-F]{64}$') { throw 'Invalid synthetic issuer digest.' }
        $storePath = "Cert:\CurrentUser\Root\$thumb"
        if (Test-Path -LiteralPath $storePath) { throw 'Fresh synthetic CA already trusted in the current user store.' }
        Write-Host 'D04 hosted diagnostic: exact synthetic CA absent before import.'
        $primary = $cleanup = $null
        try {
            $import = Start-Step $pwsh @('-NoProfile','-NonInteractive','-CommandWithArgs',$importPublicCa.ToString(),$public,$sha256)
            try { [void](Wait-Step $import $name 30) } finally { $import.Process.Dispose() }
            if (!(Test-Path -LiteralPath $storePath)) { throw 'Synthetic CA missing after import.' }
            Write-Host 'D04 hosted diagnostic: exact synthetic CA became trusted.'
        } catch {
            $cause = $_.Exception
            $primary = if ($cause.Data['D04Safe']) { $cause.Message } else { 'Focused synthetic import failed.' }
            [Console]::Error.WriteLine("D04_PRIMARY_FAILURE=$primary")
        } finally {
            try {
                if (Test-Path -LiteralPath $storePath) {
                    $installed = Get-Item -LiteralPath $storePath
                    try {
                        if ($installed.GetCertHashString('SHA256') -cne $sha256) { throw 'Refusing to remove a different certificate.' }
                    } finally { $installed.Dispose() }
                    $delete = Start-Step (Join-Path $env:SystemRoot 'System32/certutil.exe') @('-f','-user','-delstore','Root',$thumb)
                    try { [void](Wait-Step $delete 'remove exact synthetic current-user CA' 30) }
                    finally { $delete.Process.Dispose() }
                }
                if (Test-Path -LiteralPath $storePath) { throw 'Synthetic CA remains trusted.' }
                Write-Host 'D04 hosted diagnostic: exact synthetic CA absent after cleanup.'
            } catch {
                $cleanup = 'Exact current-user synthetic root cleanup failed.'
                [Console]::Error.WriteLine("D04_CLEANUP_FAILURE=$cleanup")
            }
        }
        if ($primary -or $cleanup) { throw 'Focused synthetic CA test did not pass.' }
    }
} finally {
    if (Test-Path -LiteralPath $dir) { Remove-Item -LiteralPath $dir -Recurse -Force }
}
