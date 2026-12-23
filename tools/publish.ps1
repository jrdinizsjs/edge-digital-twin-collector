# =============================================================================
# publish.ps1  -  Prepara (e opcionalmente publica) uma versao OTA do firmware
# =============================================================================
# O QUE FAZ
#   1. Le a versao em platformio.ini (FW_VERSION).
#   2. Compila o firmware (pio run).
#   3. Copia o firmware.bin para a pasta ota_release\.
#   4. Calcula o tamanho e o SHA-256 do arquivo e escreve o version.json ao lado.
#   5. (opcional) Copia os dois arquivos para o seu clone do repositorio OTA, faz
#      commit e push.
#
# COMO USAR (na raiz do projeto, no PowerShell)
#   .\tools\publish.ps1                                  -> so gera ota_release\
#   .\tools\publish.ps1 -RepoPath "C:\...\meu-repositorio-ota"   -> gera e publica
#
# SEM GIT: gere so a pasta ota_release\ e arraste firmware.bin e version.json
# para o repositorio pelo navegador (Add file > Upload files).
# =============================================================================
param([string]$RepoPath = "")

$ErrorActionPreference = "Stop"
Set-Location (Split-Path -Parent $PSScriptRoot)   # vai para a raiz do projeto

# 1) Versao definida no platformio.ini (linha -DFW_VERSION=\"x.y.z\")
$ini = Get-Content "platformio.ini" -Raw
if ($ini -notmatch 'FW_VERSION=\\"([0-9]+\.[0-9]+\.[0-9]+)\\"') {
    throw "FW_VERSION nao encontrada no platformio.ini"
}
$version = $Matches[1]
Write-Host "Versao: $version"

# 2) Compilar
pio run
if ($LASTEXITCODE -ne 0) { throw "Falha na compilacao (pio run)" }

$bin = ".pio\build\esp32-s3-n16r8\firmware.bin"
if (-not (Test-Path $bin)) { throw "firmware.bin nao encontrado em $bin" }

# 3) e 4) Copiar e calcular tamanho + SHA-256
New-Item -ItemType Directory -Force "ota_release" | Out-Null
Copy-Item $bin "ota_release\firmware.bin" -Force
$size = (Get-Item "ota_release\firmware.bin").Length
$sha  = (Get-FileHash "ota_release\firmware.bin" -Algorithm SHA256).Hash.ToLower()

$json = ([ordered]@{
    version = $version
    file    = "firmware.bin"
    size    = $size
    sha256  = $sha
} | ConvertTo-Json)

# Grava em UTF-8 SEM "BOM" (o Set-Content do PowerShell 5 poderia incluir o BOM).
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText((Join-Path (Get-Location) "ota_release\version.json"), $json, $utf8NoBom)

Write-Host ""
Write-Host "Gerado em ota_release\ :"
Write-Host "  versao : $version"
Write-Host "  tamanho: $size bytes"
Write-Host "  sha256 : $sha"

# 5) Publicar (opcional)
if ($RepoPath -ne "") {
    if (-not (Test-Path (Join-Path $RepoPath ".git"))) { throw "'$RepoPath' nao e um repositorio git" }
    Copy-Item "ota_release\firmware.bin" $RepoPath -Force
    Copy-Item "ota_release\version.json" $RepoPath -Force
    git -C $RepoPath add firmware.bin version.json
    git -C $RepoPath commit -m "firmware $version"
    git -C $RepoPath push
    Write-Host "Publicado no repositorio: $RepoPath"
} else {
    Write-Host ""
    Write-Host "Para publicar: envie firmware.bin e version.json (pasta ota_release) ao repositorio no GitHub."
}
