param(
    [string]$VenvDir = "$env:LOCALAPPDATA\jp-video-zh-sub\venv",
    [switch]$Force,
    [switch]$CheckOnly
)

$ErrorActionPreference = "Stop"

function Test-EnvReady {
    param([string]$PythonExe)
    if (-not (Test-Path -LiteralPath $PythonExe)) {
        return $false
    }
    $checkCode = @"
import os, sys, pathlib
sp = pathlib.Path(sys.prefix) / 'Lib' / 'site-packages'
for rel in ('nvidia/cublas/bin', 'nvidia/cudnn/bin'):
    p = sp / rel
    if p.exists():
        os.add_dll_directory(str(p))
        os.environ['PATH'] = str(p) + os.pathsep + os.environ.get('PATH', '')
import torch, ctranslate2, onnxruntime, transformers
assert torch.cuda.is_available(), 'CUDA is not available in PyTorch'
assert ctranslate2.__version__ == '4.6.0', f'Expected ctranslate2==4.6.0, got {ctranslate2.__version__}'
types = ctranslate2.get_supported_compute_types('cuda')
assert 'float16' in types, f'float16 not in CUDA compute types: {types}'
print('ENV_CHECK_OK', torch.__version__, torch.cuda.get_device_name(0), 'ctranslate2', ctranslate2.__version__, 'ort', onnxruntime.__version__, 'transformers', transformers.__version__)
"@
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    $out = & $PythonExe -W ignore::UserWarning -c $checkCode 2>&1
    $exitCode = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    if ($exitCode -eq 0) {
        Write-Output ($out | Out-String).Trim()
        return $true
    }
    if ($CheckOnly) {
        Write-Output ($out | Out-String).Trim()
    }
    return $false
}

$py = Join-Path $VenvDir "Scripts\python.exe"

if (-not $Force) {
    if (Test-EnvReady -PythonExe $py) {
        Write-Output "ENV_READY: $VenvDir"
        exit 0
    }
}

if ($CheckOnly) {
    Write-Error "ENV_NOT_READY: $VenvDir"
    exit 1
}

$uvCmd = Get-Command uv -ErrorAction SilentlyContinue
if ($uvCmd) {
    $uv = $uvCmd.Source
} elseif (Test-Path -LiteralPath "$env:USERPROFILE\.local\bin\uv.exe") {
    $uv = "$env:USERPROFILE\.local\bin\uv.exe"
} else {
    Write-Error "uv not found in PATH or $env:USERPROFILE\.local\bin\uv.exe. Please install uv first."
    exit 1
}

Write-Output "Creating Python 3.11 venv at $VenvDir using $uv ..."
$parentDir = Split-Path -Parent $VenvDir
if ($parentDir -and -not (Test-Path -LiteralPath $parentDir)) {
    New-Item -ItemType Directory -Force -Path $parentDir | Out-Null
}
if ($Force -and (Test-Path -LiteralPath $VenvDir)) {
    Remove-Item -LiteralPath $VenvDir -Recurse -Force
}

& $uv venv --python 3.11 $VenvDir
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Output "Installing PyTorch (CUDA 12.4)..."
& $uv pip install --python $py torch --index-url https://download.pytorch.org/whl/cu124
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Output "Installing ASR and translation dependencies (pinned for Windows stability)..."
& $uv pip install --python $py `
    faster-whisper `
    "ctranslate2==4.6.0" `
    "setuptools<81" `
    "onnxruntime==1.20.1" `
    "transformers==4.56.0" `
    accelerate `
    sentencepiece `
    safetensors `
    nvidia-cublas-cu12 `
    nvidia-cudnn-cu12
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Output "Verifying environment..."
if (-not (Test-EnvReady -PythonExe $py)) {
    Write-Error "Environment verification failed after installation."
    exit 1
}
Write-Output "ENV_READY: $VenvDir"
