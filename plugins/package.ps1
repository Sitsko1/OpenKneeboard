param([string]$OutDir = "$PSScriptRoot/target/plugins")
$ErrorActionPreference = 'Stop'

# Run from here so rustup picks up plugins/rust-toolchain.toml.
Push-Location $PSScriptRoot
try { cargo build --release --target wasm32-wasip2 } finally { Pop-Location }
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

New-Item -ItemType Directory -Force $OutDir | Out-Null
foreach ($dir in Get-ChildItem $PSScriptRoot -Directory | Where-Object { Test-Path "$($_.FullName)/v2.json" }) {
  $name = $dir.Name
  $stage = Join-Path ([IO.Path]::GetTempPath()) "okb-$name-$([guid]::NewGuid())"
  New-Item -ItemType Directory $stage | Out-Null
  try {
    Copy-Item "$($dir.FullName)/v2.json" $stage
    Copy-Item "$PSScriptRoot/target/wasm32-wasip2/release/$($name -replace '-', '_').wasm" "$stage/plugin.wasm"
    if (Test-Path "$($dir.FullName)/web") { Copy-Item "$($dir.FullName)/web/*" $stage -Recurse }
    Copy-Item "$PSScriptRoot/common/web/units.js" $stage
    $zip = "$OutDir/$name.zip"
    $out = "$OutDir/$name.OpenKneeboardPlugin"
    Remove-Item $zip, $out -ErrorAction SilentlyContinue
    Compress-Archive -Path "$stage/*" -DestinationPath $zip
    Rename-Item $zip "$name.OpenKneeboardPlugin"
    Write-Host "Wrote $out"
  } finally {
    Remove-Item $stage -Recurse -Force
  }
}
