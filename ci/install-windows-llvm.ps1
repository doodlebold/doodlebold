# Installs LLVM's own build of Clang (clang-cl) and LLD (lld-link) for the windows-clang presets, in a folder of its own beside the
# runner's LLVM, and puts it first on the PATH for the job's later steps.
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

# This version exactly, not the runner's, which changes with its image: it is the one the brush pixels and the package were checked
# with on Windows, and the same as the Linux packages' (install-ubuntu-appimage-packages.sh), so all move on together.
$version = '22.1.8'
# The installer's SHA-256, so a file changed on the server stops the job before anything in it runs. GitHub publishes this digest for
# the release's file, and winget's manifest has the same. A new version needs its own.
$sha256 = '16E5709785FEF73C854646241C4A92C5CD574318D1B33C63330DD7721903E55C'

$installer = Join-Path $env:RUNNER_TEMP "LLVM-$version-win64.exe"
$folder = Join-Path $env:RUNNER_TEMP "llvm-$version"

curl.exe -sSLf -o $installer "https://github.com/llvm/llvm-project/releases/download/llvmorg-$version/LLVM-$version-win64.exe"
$found = (Get-FileHash $installer -Algorithm SHA256).Hash
if ($found -ne $sha256) { throw "LLVM $version's installer has the SHA-256 $found, not the expected $sha256" }

# Unpacked, not run: the installer would replace the runner's own LLVM. lib holds Clang's headers.
7z x $installer "-o$folder" bin lib -y | Out-Null
Remove-Item $installer

# The path counts from the job's next step on, which checks that this version is the one found.
"$folder\bin" >> $env:GITHUB_PATH
"DOODLEBOLD_CLANG_VERSION=$version" >> $env:GITHUB_ENV
