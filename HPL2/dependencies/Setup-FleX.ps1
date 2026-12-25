# Install only the files used by the x64 build. Optional offline input:
# .\Setup-FleX.ps1 -Archive C:\Downloads\FleX-master.zip
[CmdletBinding()]
param([string]$Archive)

$ErrorActionPreference = 'Stop'
$revision = 'b1ea0f87b72582649c935d53fd8531b1e7335160'
$files = [ordered]@{
    'LICENSE.txt'                        = 'D198CB39C3F78DD78DCC4BE9AD9B486F2635D3279371BC562CEE9F54FF005F7A'
    'bin/win64/NvFlexReleaseCUDA_x64.dll' = 'CC4156047DEBF15D43A478E570B62821546C0CFF9DD2BC72829DADAB16F3C9D9'
    'bin/win64/cudart64_92.dll'          = '784319C6B88DF97DAE139FF5E87296AC9CA6BD70C1F16B10E2333CC6B2D2E560'
    'include/NvFlex.h'                   = '5A2D938C1E435761393293A71318D89CA526A46F5200430CC63089040C3E113A'
}
$destination = Join-Path $PSScriptRoot 'FleX'
$zip = $null
$staging = Join-Path ([IO.Path]::GetTempPath()) ("HPL2-FleX-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $staging | Out-Null
try {
    if ($Archive) {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $zip = [IO.Compression.ZipFile]::OpenRead((Get-Item -LiteralPath $Archive).FullName)
    }
    foreach ($file in $files.Keys) {
        $local = Join-Path $staging $file
        New-Item -ItemType Directory -Force -Path (Split-Path $local) | Out-Null
        if ($Archive) {
            $entry = $zip.GetEntry("FleX-master/$file")
            if (!$entry) { $entry = $zip.GetEntry("FleX-$revision/$file") }
            if (!$entry) { throw "Missing $file in FleX archive" }
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $local)
        } else {
            $url = "https://raw.githubusercontent.com/NVIDIAGameWorks/FleX/$revision/$file"
            Invoke-WebRequest -Uri $url -OutFile $local -UseBasicParsing
        }
        if ((Get-FileHash -LiteralPath $local -Algorithm SHA256).Hash -ne $files[$file]) {
            throw "FleX file did not match the pinned SDK revision: $file"
        }
    }
    foreach ($file in $files.Keys) {
        $target = Join-Path $destination $file
        New-Item -ItemType Directory -Force -Path (Split-Path $target) | Out-Null
        Copy-Item -LiteralPath (Join-Path $staging $file) -Destination $target -Force
    }
    Write-Output "Installed NVIDIA FleX 1.2 in $destination. Reopen Amnesia.sln and build x64."
} finally {
    if ($zip) { $zip.Dispose() }
    if ((Resolve-Path -LiteralPath $staging).Path -eq $staging) {
        Remove-Item -LiteralPath $staging -Recurse -Force
    }
}
