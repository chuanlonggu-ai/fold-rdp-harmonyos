param([string]$RepositoryRoot = (Join-Path $PSScriptRoot '..'))

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path $RepositoryRoot).Path
$metadataJson = & cargo metadata --format-version 1 --locked --filter-platform aarch64-unknown-linux-ohos `
  --manifest-path (Join-Path $root 'rustdesk_ffi/Cargo.toml')
if ($LASTEXITCODE -ne 0) { throw 'cargo metadata failed.' }
$metadata = $metadataJson | ConvertFrom-Json
$commit = (& git -C $root rev-parse HEAD).Trim()
$output = Join-Path $root 'docs/compliance/SBOM.spdx.json'
$kcpSysPackageId = 'SPDXRef-Cargo-kcp-sys-0.1.0'
$bundledKcpPackageId = 'SPDXRef-Native-skywind3000-KCP'
$managedKcpRelationshipKeys = @(
  "SPDXRef-Package-RemoteDeskHarmonyOS|DEPENDS_ON|$kcpSysPackageId",
  "$kcpSysPackageId|CONTAINS|$bundledKcpPackageId"
)

# Asset/vendor workflows append file-level SPDX records after the Cargo/native
# base is generated. Preserve those explicitly managed package/file records so
# refreshing Cargo dependencies cannot silently erase their provenance.
$preservedPackages = @()
$preservedFiles = @()
$preservedRelationships = @()
$preservedLicenseInfos = @()
if (Test-Path $output -PathType Leaf) {
  $existing = Get-Content -Raw $output | ConvertFrom-Json
  $preservedPackages = @($existing.packages | Where-Object {
    $_.SPDXID -like 'SPDXRef-Package-*' -and
    $_.SPDXID -ne 'SPDXRef-Package-RemoteDeskHarmonyOS'
  })
  $preservedFiles = @($existing.files)
  if ($existing.PSObject.Properties.Name -contains 'hasExtractedLicensingInfos') {
    $preservedLicenseInfos = @($existing.hasExtractedLicensingInfos)
  }
  $preservedRelationships = @($existing.relationships | Where-Object {
    $key = "$($_.spdxElementId)|$($_.relationshipType)|$($_.relatedSpdxElement)"
    $managedKcpRelationshipKeys -notcontains $key
  })
}

$app = (Get-Content -Raw (Join-Path $root 'AppScope/app.json5') | ConvertFrom-Json).app
$auth = (Get-Content -Raw (Join-Path $root 'entry/oh-package-lock.json5') | ConvertFrom-Json).packages.PSObject.Properties.Value | Where-Object { $_.name -eq '@hw-agconnect/auth' }
$sourceUrl = 'https://github.com/chuanlonggu-ai/fold-rdp-harmonyos'
$packages = [System.Collections.Generic.List[object]]::new()
$packages.Add([ordered]@{
  name = '折屏远程桌面'
  SPDXID = 'SPDXRef-Package-RemoteDeskHarmonyOS'
  versionInfo = $app.versionName
  downloadLocation = "$sourceUrl/tree/v$($app.versionName)"
  filesAnalyzed = $false
  licenseConcluded = 'AGPL-3.0-or-later'
  licenseDeclared = 'AGPL-3.0-or-later'
  copyrightText = 'Copyright 2026 Li Jiong and contributors'
})
foreach ($package in ($metadata.packages | Sort-Object name, version)) {
  if ([string]::IsNullOrWhiteSpace($package.license)) {
    throw "Cargo package has no declared license: $($package.name) $($package.version)"
  }
  $safe = ($package.name + '-' + $package.version) -replace '[^A-Za-z0-9.-]', '-'
  $packages.Add([ordered]@{
    name = $package.name
    SPDXID = "SPDXRef-Cargo-$safe"
    versionInfo = [string]$package.version
    downloadLocation = if ($package.source) { [string]$package.source } else { 'NOASSERTION' }
    filesAnalyzed = $false
    licenseConcluded = [string]$package.license
    licenseDeclared = [string]$package.license
    copyrightText = 'NOASSERTION'
  })
}
$native = @(
  @('RustDesk-protocol','93d064a9b0eb58ab94db88ff727a877ef773c0d8','AGPL-3.0','https://github.com/rustdesk/rustdesk'),
  @('FreeRDP-WinPR','dae8276ac7361b8d14f7b87d41163fe03dbb944e+tree.e5d481626239b9c7627c4dd60f2f3bfe34a8c472','Apache-2.0','https://github.com/Mydstiny/RemoteDesktopHarmonyOS'),
  @('OpenSSL','3.5.9','Apache-2.0','https://github.com/openssl/openssl/releases/download/openssl-3.5.9/openssl-3.5.9.tar.gz'),
  @('FFmpeg','bundled-ohos','LGPL-2.1-or-later','https://ffmpeg.org/'),
  @('libssh2','1.11.1','BSD-3-Clause','https://www.libssh2.org/'),
  @('Mbed-TLS','bundled-ohos','Apache-2.0','https://github.com/Mbed-TLS/mbedtls'),
  @('Opus','1.5.2','BSD-3-Clause','https://opus-codec.org/'),
  @('skywind3000-KCP','7f9805887b0909c52c825925f123e7a84da37167','MIT','https://github.com/skywind3000/kcp'),
  @('zlib','platform-system','Zlib','https://zlib.net/'),
  @('Huawei-AGConnect-Auth',$auth.version,'LicenseRef-Huawei-AGConnect','https://developer.huawei.com/')
)
foreach ($item in $native) {
  $id = ($item[0] -replace '[^A-Za-z0-9.-]', '-')
  $packages.Add([ordered]@{
    name = $item[0]; SPDXID = "SPDXRef-Native-$id"; versionInfo = $item[1]
    downloadLocation = $item[3]; filesAnalyzed = $false
    licenseConcluded = $item[2]; licenseDeclared = $item[2]
    copyrightText = 'See THIRD_PARTY_NOTICES.md'
  })
}
foreach ($package in $preservedPackages) {
  $packages.Add($package)
}
$relationships = [System.Collections.Generic.List[object]]::new()
foreach ($relationship in $preservedRelationships) {
  $relationships.Add($relationship)
}
$relationships.Add([ordered]@{
  spdxElementId = 'SPDXRef-Package-RemoteDeskHarmonyOS'
  relationshipType = 'DEPENDS_ON'
  relatedSpdxElement = $kcpSysPackageId
})
$relationships.Add([ordered]@{
  spdxElementId = $kcpSysPackageId
  relationshipType = 'CONTAINS'
  relatedSpdxElement = $bundledKcpPackageId
})
$document = [ordered]@{
  spdxVersion = 'SPDX-2.3'
  dataLicense = 'CC0-1.0'
  SPDXID = 'SPDXRef-DOCUMENT'
  name = "Fold-RDP-$($app.versionName)-$($app.versionCode)"
  documentNamespace = "$sourceUrl/spdx/$($app.versionName)-$($app.versionCode)"
  creationInfo = [ordered]@{
    created = (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')
    creators = @('Tool: scripts/generate_sbom.ps1', 'Organization: RemoteDeskHarmonyOS')
  }
  packages = $packages
  files = $preservedFiles
  relationships = $relationships
  hasExtractedLicensingInfos = $preservedLicenseInfos
}
$json = $document | ConvertTo-Json -Depth 12
[IO.File]::WriteAllText($output, $json + [Environment]::NewLine, [Text.UTF8Encoding]::new($false))
Write-Host "Wrote SPDX SBOM with $($packages.Count) packages to $output"
