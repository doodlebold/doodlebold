# Stops the job unless the clang on the PATH is the version that the installing script named in DOODLEBOLD_CLANG_VERSION.
$ErrorActionPreference = 'Stop'

$wanted = $env:DOODLEBOLD_CLANG_VERSION
if (-not $wanted) { throw 'DOODLEBOLD_CLANG_VERSION is not set: no Clang was installed for this job' }
$found = (clang --version | Select-Object -First 1)
if ($found -notmatch "clang version $([regex]::Escape($wanted))(?![0-9])") {
    throw "This job builds with Clang $wanted, but the clang on the PATH is: $found ($((Get-Command clang).Source))"
}
"Clang: $found"
