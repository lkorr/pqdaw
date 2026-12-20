<#
.SYNOPSIS
  MT.5 (docs/reviews/MT.md M6; ARCHITECTURE "2. Threads", the integration contract 2): rejects mutable state with
  static storage duration in the code that audio tasks run, so no side channel between units can appear unnoticed.

.DESCRIPTION
  Scans src/dsp, src/engine (the engine runtime: images, voices, the interpreter, the program) and the JIT runtime
  (src/jit/src/runtime.*) for
    - namespace-scope variables (including out-of-class definitions of static data members),
    - static data members declared in a class,
    - function-local statics,
  that are not constexpr, const (the object itself, not a pointer to const), thread_local or std::atomic. Anything
  else needs a marker comment on its line (or the line above) that says why it is safe:
      // lint-static-ok: <reason>
  e.g. a lazily built table filled off the audio thread before first use.

  SW.B5: the same directories plus src/core (RT primitives, include/ and src/) and the audio-output path
  (src/app/src/audio_output.cpp) are also scanned for function-local statics that are not constexpr, constinit or
  thread_local, const or not: their initialisation may be dynamic, and a dynamically initialised local static
  (MSVC "magic statics") takes a lock on the first pass on each new thread (the SW.B4 trap found two). Make them
  constexpr / constinit (the compiler then proves constant initialisation), hoist them to namespace scope (dynamic
  init before main), or build them off-thread; the marker comment is for locals provably never reached from an audio
  thread. In src/core and the audio-output path only this check runs (not the mutable-state one).

  A text scan (comments and literals stripped, braces tracked), not a parser: it can miss exotic declarations
  (direct-initialised globals `T x(1);`, a function type inside a static member's template arguments), never
  flags a function. Exit code 0: clean; 1: findings (printed as file:line: text).

  CTest entry pq_lint_statics (tests/CMakeLists.txt); scripts/affected.ps1 runs it for changes under the scanned
  directories and this script.
#>
param([string] $Root = '', [switch] $SelfTest)
$ErrorActionPreference = 'Stop'
if (-not $Root) { $Root = Split-Path -Parent $PSScriptRoot }

# -SelfTest: the lint on a fixture of known findings and non-findings (the CTest runs it before the real scan).
if ($SelfTest) {
  $dir = Join-Path ([IO.Path]::GetTempPath()) "pq_lint_statics_$PID"
  New-Item -ItemType Directory -Force (Join-Path $dir 'src/dsp') | Out-Null
  @'
#include <atomic>
namespace pq {
int gCounter = 0;                                   // BAD 1
static float* gScratch;                             // BAD 2
const char* gName = "x";                            // BAD 3 (a mutable pointer)
struct Cache { static int hits; int f(); static int g() noexcept; static constexpr int kN = 4; };  // BAD 4 (hits)
int Cache::hits = 0;                                // BAD 5
constexpr int kOk = 1;
const int kOk2 = 2;
const char* const kOk3 = "y";
thread_local int tOk = 0;
std::atomic<int> gOk{0};
int gMarked = 0;  // lint-static-ok: test
struct T { int a, b; };
inline constexpr T kTable[] = {{1, 2}, {3, 4}};
int Cache::f() {
  static int calls = 0;                             // BAD 6
  static const int kLocal = 3;                      // BAD (SW.B5: const, not constexpr)
  static_cast<void>(kLocal);
  auto l = [] { static double memo[4]; return memo[0]; };  // BAD 7
  static const float kZ[2] = {};                    // BAD (brace initializer)
  static const float kL = [] { constexpr int n = 2; float s = 0; for (int i = 0; i < n; ++i) s += 1; return s; }();  // BAD (lambda)
  static int gBrace{0};                             // BAD (brace, mutable)
  for (int i = 0; i < 2; ++i) { if (i) { static int nested; ++nested; } }  // BAD 8
  static const double kDyn = std::sqrt(2.0);          // BAD 9 (const, but dynamic init)
  static constexpr int kC = 2;
  constinit static std::atomic<int> cOk{0};
  static thread_local int tLocal = 0;
  static const int kMarked = 1;  // lint-static-ok: test
  return calls + static_cast<int>(l()) + kC + tLocal + kMarked;
}
void declared(int x);
}  // namespace pq
'@ | Set-Content -Encoding utf8 (Join-Path $dir 'src/dsp/fixture.cpp')
  New-Item -ItemType Directory -Force (Join-Path $dir 'src/core/src') | Out-Null
  @'
namespace pq {
int gCoreState = 0;                                 // not flagged: src/core gets the local-init check only
double hz() noexcept {
  static const double h = calibrate();              // BAD 10
  static double scratch[4];                         // BAD 11
  constinit static int ok = 0;
  return h + scratch[0] + ok;
}
}  // namespace pq
'@ | Set-Content -Encoding utf8 (Join-Path $dir 'src/core/src/fixture.cpp')
  $out = & pwsh -NoProfile -File $PSCommandPath -Root $dir 2>&1 | Out-String
  Remove-Item -Recurse -Force $dir
  $bad = ([regex]::Matches($out, 'fixture\.cpp:\d+:')).Count
  if ($bad -ne 15) { Write-Host $out; Write-Host "lint_statics self-test: expected 15 findings, got $bad"; exit 1 }
  Write-Host 'lint_statics self-test: 15 of 15 findings, no false ones'
  exit 0
}

$files = @()
foreach ($d in 'src/dsp', 'src/engine', 'src/core') {
  $p = Join-Path $Root $d
  if (Test-Path $p) { $files += Get-ChildItem -Path $p -Recurse -File -Include *.cpp, *.h }
}
$jit = Join-Path $Root 'src/jit/src'
if (Test-Path $jit) { $files += Get-ChildItem -Path $jit -File -Filter 'runtime.*' }
$audioOut = Join-Path $Root 'src/app/src/audio_output.cpp'
if (Test-Path $audioOut) { $files += Get-Item $audioOut }
# Files that get only the local-init check (SW.B5): src/core, the audio-output path.
$localOnly = '^src/(core/|app/src/audio_output\.cpp$)'

$allowed = '\b(constexpr|constinit\s+const|thread_local)\b|\bstd::atomic\b|\batomic<|\bstd::atomic_flag\b|\bstd::once_flag\b'
$skipStmt = '^(using|typedef|template\s*<[^>]*>\s*(class|struct|using|concept)|friend|namespace|static_assert|class|struct|union|enum|extern|return|public|private|protected|case|default|goto|break|continue|delete|throw|co_return|operator)\b'

# Top-level const: the declared object is const (`const T x`, `T const x`, `T* const x`), not a pointer to const.
function Test-ConstObject([string] $decl) {
  $d = ($decl -split '=|\{', 2)[0]
  if ($d -match '\*\s*const\b') { return $true }
  if ($d -match '\*') { return $false }  # a mutable pointer (to const or not)
  return $d -match '\bconst\b'
}

# A variable declaration (not a function): no '(' before the first '=' / '{', or an '=' before any '('.
function Test-Variable([string] $s) {
  $p = $s.IndexOf('('); $e = $s.IndexOf('='); $b = $s.IndexOf('{')
  if ($p -lt 0) { return $s -match '\w' }
  if ($e -ge 0 -and $e -lt $p) { return $true }
  if ($b -ge 0 -and $b -lt $p) { return $true }
  return $false
}

$findings = [Collections.Generic.List[string]]::new()
foreach ($f in $files) {
  $raw = [IO.File]::ReadAllText($f.FullName)
  $rel = [IO.Path]::GetRelativePath($Root, $f.FullName) -replace '\\', '/'
  $mutableCheck = $rel -notmatch $localOnly
  $lines = $raw -split "`n"
  $okLines = [Collections.Generic.HashSet[int]]::new()
  for ($i = 0; $i -lt $lines.Count; ++$i) {
    if ($lines[$i] -match 'lint-static-ok:') { [void]$okLines.Add($i + 1); [void]$okLines.Add($i + 2) }
  }
  # Strip comments, string and char literals (keep newlines for line numbers) and preprocessor lines.
  $sb = [Text.StringBuilder]::new($raw.Length)
  $n = $raw.Length; $i = 0; $lineStart = $true
  while ($i -lt $n) {
    $c = $raw[$i]
    if ($lineStart -and $c -eq '#') {  # preprocessor line (with continuations)
      while ($i -lt $n -and -not ($raw[$i] -eq "`n" -and $raw[$i - 1] -ne '\')) { ++$i }
      continue
    }
    if ($c -eq "`n") { [void]$sb.Append($c); ++$i; $lineStart = $true; continue }
    if ($c -ne ' ' -and $c -ne "`t" -and $c -ne "`r") { $lineStart = $false }
    if ($c -eq '/' -and $i + 1 -lt $n -and $raw[$i + 1] -eq '/') { while ($i -lt $n -and $raw[$i] -ne "`n") { ++$i }; continue }
    if ($c -eq '/' -and $i + 1 -lt $n -and $raw[$i + 1] -eq '*') {
      $i += 2
      while ($i + 1 -lt $n -and -not ($raw[$i] -eq '*' -and $raw[$i + 1] -eq '/')) { if ($raw[$i] -eq "`n") { [void]$sb.Append("`n") }; ++$i }
      $i += 2; continue
    }
    if ($c -eq 'R' -and $i + 1 -lt $n -and $raw[$i + 1] -eq '"' -and ($i -eq 0 -or $raw[$i - 1] -notmatch '\w')) {  # raw string
      $open = $raw.IndexOf('(', $i); $delim = ')' + $raw.Substring($i + 2, $open - $i - 2) + '"'
      $end = $raw.IndexOf($delim, $open); if ($end -lt 0) { $end = $n - $delim.Length }
      for ($k = $i; $k -lt $end + $delim.Length; ++$k) { if ($raw[$k] -eq "`n") { [void]$sb.Append("`n") } }
      [void]$sb.Append('""'); $i = $end + $delim.Length; continue
    }
    if ($c -eq '"' -or ($c -eq "'" -and -not ($i -gt 0 -and $raw[$i - 1] -match '[0-9A-Fa-f]' -and $i + 1 -lt $n -and $raw[$i + 1] -match '[0-9A-Fa-f]'))) {
      $q = $c; ++$i
      while ($i -lt $n -and $raw[$i] -ne $q) { if ($raw[$i] -eq '\') { ++$i }; ++$i }
      ++$i; [void]$sb.Append("$q$q"); continue
    }
    [void]$sb.Append($c); ++$i
  }
  $text = $sb.ToString()

  # Scopes: ns (namespace / file), class, func (function bodies and blocks inside them), init (a brace initializer at
  # namespace or class scope: the statement goes on), enum.
  $stack = [Collections.Generic.List[string]]::new(); $stack.Add('ns')
  $buf = [Text.StringBuilder]::new(); $bufLine = 1; $line = 1
  $bufs = [Collections.Generic.List[object]]::new(); $bufs.Add(@($buf, $bufLine))
  foreach ($ch in $text.ToCharArray()) {
    if ($ch -eq "`n") { ++$line }
    $top = $stack[$stack.Count - 1]
    if ($ch -eq '{') {
      $h = $buf.ToString().Trim()
      if ($top -eq 'func' -and $h -match '^(\[\[[^\]]*\]\]\s*)*(inline\s+)?static\s') { $kind = 'init' }  # a local static's brace / lambda initializer
      elseif ($top -eq 'func') { $kind = 'func' }
      elseif ($top -eq 'init') { $kind = 'init' }
      elseif ($h -match '\bnamespace\b' -or $h -match '^extern\s*""$') { $kind = 'ns' }
      elseif ($h -match '\benum\b') { $kind = 'enum' }
      elseif ($h -match '(^|[\s;}])(class|struct|union)\b' -and $h -notmatch '=') { $kind = 'class' }
      elseif ($h -match '\)\s*(const|noexcept(\s*\([^)]*\))?|override|final|mutable|->\s*[\w:<>,\s\*&]+|\s)*$' -or $h -match '\b(try|else|do)$' -or $h -match '\]\s*$') { $kind = 'func' }
      elseif ($h -match '^\s*$' -and $top -ne 'ns' -and $top -ne 'class') { $kind = 'func' }
      else { $kind = 'init' }
      $stack.Add($kind)
      if ($kind -eq 'init') { [void]$buf.Append('{') }
      elseif ($kind -ne 'func' -or $top -ne 'func') { $buf = [Text.StringBuilder]::new(); $bufLine = $line; $bufs.Add(@($buf, $bufLine)) }
      else { $buf.Clear() | Out-Null; $bufLine = $line }
      continue
    }
    if ($ch -eq '}') {
      if ($stack.Count -gt 1) {
        $kind = $stack[$stack.Count - 1]; $stack.RemoveAt($stack.Count - 1)
        $top = $stack[$stack.Count - 1]
        if ($kind -eq 'init') { [void]$buf.Append('}'); continue }
        if ($kind -ne 'func' -or $top -ne 'func') {
          $bufs.RemoveAt($bufs.Count - 1); $buf = $bufs[$bufs.Count - 1][0]
        }
        $buf.Clear() | Out-Null; $bufLine = $line
      }
      continue
    }
    if ($ch -eq ';' -and $top -ne 'init' -and $top -ne 'enum') {
      $stmt = ($buf.ToString() -replace '\s+', ' ').Trim()
      $at = $bufLine + ($buf.ToString().Length - $buf.ToString().TrimStart().Length - ($buf.ToString().Substring(0, $buf.ToString().Length - $buf.ToString().TrimStart().Length) -replace "[^`n]", '').Length) * 0
      # the statement's first line: count newlines before its first non-space character
      $lead = $buf.ToString().Substring(0, $buf.ToString().Length - $buf.ToString().TrimStart().Length)
      $at = $bufLine + ($lead -split "`n").Count - 1
      $buf.Clear() | Out-Null; $bufLine = $line
      if (-not $stmt) { continue }
      $s = $stmt -replace '^(\[\[[^\]]*\]\]\s*)+', ''
      $isStatic = $s -match '^(inline\s+)?static\s' -or $s -match '^static\s+inline\s'
      $flag = $false
      $declHead = ($s -split '[={(]', 2)[0]  # the specifiers and declarator (not an initializer lambda's body)
      if ($top -eq 'func' -and $isStatic -and $declHead -notmatch '\b(constexpr|constinit|thread_local)\b' -and -not $okLines.Contains($at)) {
        $body = $s -replace '^(inline\s+)?static\s+(inline\s+)?', ''
        if ($body -notmatch $skipStmt -and (Test-Variable $body)) { $findings.Add("${rel}:${at}: [local static, not constexpr/constinit] $stmt"); continue }
      }
      if (-not $mutableCheck) { continue }
      if ($top -eq 'ns') {
        $body = $s -replace '^(static|inline)\s+', '' -replace '^(static|inline)\s+', ''
        if ($body -notmatch $skipStmt -and (Test-Variable $body)) { $flag = $true }
      } elseif ($top -eq 'class' -or $top -eq 'func') {
        if ($isStatic) {
          $body = $s -replace '^(inline\s+)?static\s+(inline\s+)?', ''
          if ($body -notmatch $skipStmt -and (Test-Variable $body)) { $flag = $true }
        }
      }
      if ($flag -and $declHead -notmatch $allowed -and -not (Test-ConstObject ($s -replace '^(inline\s+)?static\s+(inline\s+)?', '')) -and -not $okLines.Contains($at)) {
        $findings.Add("${rel}:${at}: $stmt")
      }
      continue
    }
    if ($top -ne 'func' -or $true) { [void]$buf.Append($ch) }
  }
}

if ($findings.Count -gt 0) {
  Write-Host "lint_statics: $($findings.Count) mutable or dynamically initialised static(s) in audio-task code (ARCHITECTURE '2. Threads', contract 2):"
  $findings | ForEach-Object { Write-Host "  $_" }
  Write-Host "Mutable: make it constexpr / const / thread_local / std::atomic or move it into the unit's state."
  Write-Host "[local static]: make it constexpr / constinit (the first pass through a dynamic local static locks), hoist it"
  Write-Host "to namespace scope or build it off-thread. Or mark the line with"
  Write-Host "  // lint-static-ok: <why no audio task writes it while units run / why no audio thread reaches it>"
  exit 1
}
Write-Host "lint_statics: $($files.Count) files clean"
exit 0
