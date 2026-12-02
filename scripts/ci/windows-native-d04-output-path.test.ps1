# Exercise the actual D04 path and pin statements without running a packaged host.
$ErrorActionPreference = 'Stop'
$native = (Get-Item -LiteralPath (Join-Path $PSScriptRoot '../../windows/native-source')).FullName
$tokens = $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile((Join-Path $native 'build-windows.ps1'), [ref]$tokens, [ref]$errors)
if ($errors) { throw 'The native build source must parse.' }

$pathStatements = foreach ($statement in $ast.EndBlock.Statements) {
    if (($statement -is [Management.Automation.Language.AssignmentStatementAst] -and
            $statement.Left -is [Management.Automation.Language.VariableExpressionAst] -and
            $statement.Left.VariablePath.UserPath -in @('OutputDirectory', 'build', 'd04Header')) -or
        ($statement -is [Management.Automation.Language.PipelineAst] -and
            $statement.Extent.Text -ceq '& (Join-Path $sourceRoot ''write-native-d04-pin.ps1'') -OutputPath $d04Header')) {
        $statement.Extent.Text
    }
}
if (@($pathStatements).Count -lt 3) { throw 'Expected the native build path and pin generator statements.' }

$root = Join-Path ([IO.Path]::GetTempPath()) ('cx-d04-pin-' + [guid]::NewGuid().ToString('N'))
$caller = Join-Path $root 'caller'
$process = Join-Path $root 'process'
$relative = 'relative output\build'
$expected = Join-Path $caller ($relative + '\ordinary-d04-provider.generated.h')
$unexpected = Join-Path $process ($relative + '\ordinary-d04-provider.generated.h')
$oldCwd = [Environment]::CurrentDirectory
$oldPin = $env:D04_PROVIDER_ORIGIN
New-Item -ItemType Directory -Path (Split-Path $expected), (Split-Path $unexpected) -Force | Out-Null
try {
    Push-Location -LiteralPath $caller
    try {
        # PowerShell's provider location and .NET's process CWD can differ.
        [Environment]::CurrentDirectory = $process
        $env:D04_PROVIDER_ORIGIN = ''
        $sourceRoot = $native
        $OutputDirectory = 'relative output'
        . ([scriptblock]::Create($pathStatements -join [Environment]::NewLine))
        if ($d04Header -cne $expected -or -not (Test-Path -LiteralPath $expected -PathType Leaf) -or
            (Test-Path -LiteralPath $unexpected) -or
            [IO.File]::ReadAllText($expected).Trim() -cne '#define CX_D04_PROVIDER_ORIGIN L""') {
            throw 'The relative native output must generate and reference its D04 pin under the PowerShell caller location, not the process CWD.'
        }
        Write-Host 'Relative native output: generated D04 pin and forced-include path match the caller location.'
    } finally {
        [Environment]::CurrentDirectory = $oldCwd
        Pop-Location
    }
} finally {
    $env:D04_PROVIDER_ORIGIN = $oldPin
    Remove-Item -LiteralPath $root -Recurse -Force
}
