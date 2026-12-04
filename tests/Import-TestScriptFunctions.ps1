param([string] $SourcePath)

$tokens = $null
$parseErrors = $null
$scriptAst = [System.Management.Automation.Language.Parser]::ParseFile($SourcePath, [ref] $tokens, [ref] $parseErrors)
if ($parseErrors) { throw ($parseErrors | Out-String) }
foreach ($definition in $scriptAst.EndBlock.Statements) {
  if ($definition -is [System.Management.Automation.Language.FunctionDefinitionAst]) {
    . ([scriptblock]::Create($definition.Extent.Text))
  }
}
$scriptAst
