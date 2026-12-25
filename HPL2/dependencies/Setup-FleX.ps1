# Install only the files used by the x64 build. Optional offline input:
# .\Setup-FleX.ps1 -Archive C:\Downloads\FleX-master.zip
# Add -IncludeD3D11 to install the experimental Direct3D backend alongside CUDA.
[CmdletBinding()]
param([string]$Archive, [switch]$IncludeD3D11)

$ErrorActionPreference = 'Stop'
$revision = 'b1ea0f87b72582649c935d53fd8531b1e7335160'
$files = [ordered]@{
    'LICENSE.txt'                        = 'D198CB39C3F78DD78DCC4BE9AD9B486F2635D3279371BC562CEE9F54FF005F7A'
    'bin/win64/NvFlexReleaseCUDA_x64.dll' = 'CC4156047DEBF15D43A478E570B62821546C0CFF9DD2BC72829DADAB16F3C9D9'
    'bin/win64/cudart64_92.dll'          = '784319C6B88DF97DAE139FF5E87296AC9CA6BD70C1F16B10E2333CC6B2D2E560'
    'include/NvFlex.h'                   = '5A2D938C1E435761393293A71318D89CA526A46F5200430CC63089040C3E113A'
}
if ($IncludeD3D11) {
    $files['bin/win64/NvFlexReleaseD3D_x64.dll'] = 'B79E4680DC16B3E5AA47BD653E23C9383380722D35A97AF0BDB49623BE53118D'
    $files['bin/win64/GFSDK_Aftermath_Lib.x64.dll'] = '51DE58AEDA0A44955FF9D00D617E2DEDC78E66BF738BDAD3D332B18888BB8F4A'
    $files['bin/win64/amd_ags_x64.dll'] = '37BF20436643DB1E483FC44A20FF5EC50ABAF0C6A863A2EAFAAC03E9E5CDBD27'
    $files['bin/win64/nvToolsExt64_1.dll'] = 'A6C3C8948417D9941D5A2726350DCA6525B81FC2041762D13DDA8F7DA90EECB7'
    $files['external/ags_lib/LICENSE.txt'] = '8AE20176F95A97A9D233AC490612DAB6C0905F4053B094C8EDDE828724D89C65'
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
