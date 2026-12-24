<#
.SYNOPSIS
  Download the speech model of the F12 report's Dictate button into %LOCALAPPDATA%\pqdaw\models.

.DESCRIPTION
  Whisper "small.en" (OpenAI, MIT), quantised for whisper.cpp: 190 MB, English. It runs on this computer; nothing that is
  said leaves it. Without the file the app works as before and Dictate says what is missing. See docs/DEPENDENCIES.md.

  The file is checked against the SHA-256 pinned below before it gets its name. Re-running is a no-op when it is there.

.PARAMETER From
  A copy that is already on this computer, instead of the download (checked the same way).

.EXAMPLE
  ./scripts/get-voice-model.ps1
#>
param([string]$From = '')
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'  # the progress bar makes Invoke-WebRequest many times slower

$name = 'ggml-small.en-q5_1.bin'
$url = "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/$name"
$sha256 = 'bfdff4894dcb76bbf647d56263ea2a96645423f1669176f4844a1bf8e478ad30'

$dir = Join-Path $env:LOCALAPPDATA 'pqdaw\models'
$dest = Join-Path $dir $name
function Test-Model([string]$path) { (Get-FileHash -Algorithm SHA256 $path).Hash.ToLowerInvariant() -eq $sha256 }
if ((Test-Path $dest) -and (Test-Model $dest)) {
  Write-Host "The voice model is already there: $dest"
  return
}
New-Item -ItemType Directory -Force $dir | Out-Null
$part = Join-Path $dir "$name.$([guid]::NewGuid().ToString('N')).part"
try {
  if ($From) { Copy-Item $From $part }
  else {
    Write-Host "Downloading $url (190 MB)"
    Invoke-WebRequest -Uri $url -OutFile $part -UseBasicParsing
  }
  if (-not (Test-Model $part)) { throw "$name does not have the expected SHA-256 ($sha256)" }
  Move-Item -Force $part $dest
  Write-Host "Voice model installed: $dest"
} finally {
  Remove-Item -Force -ErrorAction SilentlyContinue $part
}
