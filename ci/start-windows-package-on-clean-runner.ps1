# Unpacks the Windows zip, starts doodlebold.exe from it with a file, and checks that it quits cleanly, on a runner that never built
# it. The runner has no graphics card, so Mesa's software OpenGL stands in. Needs GH_TOKEN, to download Mesa.
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
Set-Location (Join-Path $PSScriptRoot '..')

$mesaRelease = '26.2.5'  # a release of pal1000/mesa-dist-win, pinned so the check doesn't change under us
$env:QT_OPENGL = 'software'

Expand-Archive (Get-ChildItem build-windows-clang-release/Doodlebold-*.zip).FullName -DestinationPath smoke
$bin = (Get-ChildItem smoke -Recurse -Filter doodlebold.exe).DirectoryName
# The animation's sound plays through Qt Multimedia: 0.1.53 shipped without it, and played no sound.
if (-not (Get-ChildItem smoke -Recurse -Filter Qt6Multimedia.dll)) { throw 'The zip has no Qt6Multimedia.dll' }
# THIRD-PARTY-NOTICES.txt doesn't list FFmpeg's libraries or Direct3D's shader compilers, so a zip that holds them can't go out.
foreach ($file in 'avcodec-*.dll', 'ffmpegmediaplugin.dll', 'd3dcompiler_*.dll', 'dxcompiler.dll', 'dxil.dll') {
    if (Get-ChildItem smoke -Recurse -Filter $file) { throw "The zip holds $file" }
}
gh release download $mesaRelease --repo pal1000/mesa-dist-win --pattern 'mesa3d-*-release-msvc.7z' --dir mesa
7z x (Get-ChildItem mesa/*.7z).FullName -omesa x64 -y | Out-Null
Copy-Item mesa/x64/opengl32.dll (Join-Path $bin 'opengl32sw.dll')
Copy-Item mesa/x64/*.dll $bin -Exclude opengl32.dll
tools/windows-start-and-quit.ps1 -Exe (Join-Path $bin 'doodlebold.exe') -Open tests/fixtures/imagemagick-8bit.psd -Seconds 20
exit $LASTEXITCODE
