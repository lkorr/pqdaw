# Dot-source to enter the Visual Studio x64 developer environment (cl.exe, link.exe, dumpbin on PATH).
# Idempotent: does nothing if cl.exe is already available.
#
# Enter-VsDevShell takes ~2.5 s, so what it sets is cached (BS.3) in %LOCALAPPDATA%\pqdaw\vsenv-cache.json: the variables
# it added, and the directories it added to PATH. The cache is used only while the installation's version files
# are the ones it was made from (an update rewrites them) and its cl.exe exists; delete the file to start over.
if (Get-Command cl.exe -ErrorAction SilentlyContinue) { return }

$vsCacheFile = Join-Path $env:LOCALAPPDATA 'pqdaw\vsenv-cache.json'
function Get-VsStamp([string] $vs) {
  $files = @("$vs\VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt", "$vs\Common7\Tools\VsDevCmd.bat")
  $kits = "${env:ProgramFiles(x86)}\Windows Kits\10\Include"
  $sdk = if (Test-Path $kits) { (Get-ChildItem $kits -Directory | Sort-Object Name | ForEach-Object Name) -join ',' } else { '' }
  return (@($files | ForEach-Object { if (Test-Path $_) { '{0}:{1}' -f $_, (Get-Item $_).LastWriteTimeUtc.Ticks } else { "$_`:missing" } }) + $sdk) -join '|'
}
try {
  $c = Get-Content $vsCacheFile -Raw -ErrorAction Stop | ConvertFrom-Json
  if ($c.stamp -eq (Get-VsStamp $c.vs) -and (Test-Path $c.cl)) {
    foreach ($p in $c.vars.PSObject.Properties) { Set-Item "env:$($p.Name)" $p.Value }
    $env:PATH = (@($c.front) + $env:PATH + @($c.back) | Where-Object { $_ }) -join ';'
    if (Get-Command cl.exe -ErrorAction SilentlyContinue) { return }
  }
} catch { }   # no cache, or an unreadable one: made again below

$installer = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer'
$vsBefore = @{}; Get-ChildItem env: | ForEach-Object { $vsBefore[$_.Name] = $_.Value }
$env:PATH = "$installer;$env:PATH"   # VsDevCmd itself calls vswhere
$vs = & (Join-Path $installer 'vswhere.exe') -latest -products * `
  -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio with the C++ x64 toolset was not found' }

Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

try {
  # Only variables it added. The ones it changed are the caller's own multi-line values, which it cuts at the first line
  # break (the rest comes back as variables named "--option"). INCLUDE, LIB … are cached whole: no cache if they were set.
  $vars = [ordered]@{}
  Get-ChildItem env: | Where-Object { $_.Name -match '^\w+$' -and $_.Name -notmatch '^(PATH|__VSCMD_PREINIT_PATH)$' -and -not $vsBefore.ContainsKey($_.Name) } |
    ForEach-Object { $vars[$_.Name] = $_.Value }
  # The new PATH entries, in order: those before the first one that was there, and those after (Visual Studio's own cmake
  # and ninja, which must stay behind the caller's).
  $had = @($vsBefore['PATH'] -split ';' | Where-Object { $_ }); $front = @(); $back = @(); $seen = $false
  foreach ($d in ($env:PATH -split ';' | Where-Object { $_ })) {
    if ($had -contains $d) { $seen = $true } elseif ($seen) { $back += $d } else { $front += $d }
  }
  if ($vars.Contains('INCLUDE') -and $vars.Contains('LIB') -and $vars.Contains('LIBPATH')) {
    New-Item -ItemType Directory -Force (Split-Path $vsCacheFile) | Out-Null
    $tmp = "$vsCacheFile.$PID.tmp"   # written whole, then renamed: several builds may start at once
    @{ stamp = (Get-VsStamp $vs); vs = $vs; cl = (Get-Command cl.exe).Source; front = $front; back = $back; vars = $vars } |
      ConvertTo-Json -Depth 4 | Set-Content $tmp
    Move-Item -Force $tmp $vsCacheFile
  }
} catch { Write-Host "vsenv.ps1: environment not cached ($_)" }