[CmdletBinding()]
param([Parameter(Mandatory=$true)][string]$OutputPath)
$ErrorActionPreference = 'Stop'
$value = [Environment]::GetEnvironmentVariable('D04_PROVIDER_ORIGIN')
if ($null -eq $value) { $value = '' }
if ($value -ne '') {
    $uri = $null
    if ($value.Length -gt 2048 -or $value -cnotmatch '\Ahttps://[a-z0-9.\[\]:-]+\z' -or
        -not [Uri]::TryCreate($value, [UriKind]::Absolute, [ref]$uri) -or
        -not $uri.IsWellFormedOriginalString() -or $uri.HostNameType -eq [UriHostNameType]::Unknown -or
        $uri.Port -le 0 -or $value -cne $uri.GetLeftPart([UriPartial]::Authority)) {
        throw 'D04_PROVIDER_ORIGIN must be one exact canonical HTTPS origin (no path or trailing slash).'
    }
}
# A forced include avoids shell/C-preprocessor quoting ambiguities. Regenerate
# even when empty so that a later default build cannot inherit a fixture pin.
[IO.File]::WriteAllText($OutputPath, ('#define CX_D04_PROVIDER_ORIGIN L"' + $value + '"' + [Environment]::NewLine), [Text.Encoding]::ASCII)
