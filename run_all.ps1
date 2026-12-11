param(
    [switch]$TestOnly,
    [switch]$SkipPlot,
    [string]$Python = "python"
)

$ErrorActionPreference = "Stop"
New-Item -ItemType Directory -Force build, results, figures | Out-Null

$targets = @(
    "test_correctness",
    "exp1_theory",
    "exp2_engineering",
    "exp2a_99pct",
    "exp3_phase_diagram",
    "exp4_gamma_sweep"
)

Write-Host "=== [1/4] Compiling C++17 benchmarks (-O3) ===" -ForegroundColor Cyan
foreach ($t in $targets) {
    Write-Host "  Compiling src/$t.cpp -> build/$t.exe"
    g++ -O3 -std=c++17 -Wall -Wextra "src/$t.cpp" -o "build/$t.exe"
    if ($LASTEXITCODE -ne 0) { throw "Failed to compile $t" }
}

Write-Host "`n=== [2/4] Running 11 correctness & invariant tests ===" -ForegroundColor Cyan
& "./build/test_correctness.exe"
if ($LASTEXITCODE -ne 0) { throw "Correctness tests failed!" }
if ($TestOnly) { exit 0 }

Write-Host "`n=== [3/4] Running Exp 1 - Exp 4 ===" -ForegroundColor Cyan
foreach ($t in @("exp1_theory", "exp2_engineering", "exp2a_99pct", "exp3_phase_diagram", "exp4_gamma_sweep")) {
    Write-Host "`n--- Running $t ---" -ForegroundColor Yellow
    & "./build/$t.exe"
    if ($LASTEXITCODE -ne 0) { throw "Experiment $t failed!" }
}

if (-not $SkipPlot) {
    Write-Host "`n=== [4/4] Generating figures from results/*.csv ===" -ForegroundColor Cyan
    foreach ($s in @("plot_exp1a_clean.py", "plot_exp2a_v2.py", "plot_exp3_clean.py", "plot_exp4_gamma.py")) {
        & $Python "scripts/$s"
        if ($LASTEXITCODE -ne 0) { throw "Plot script $s failed!" }
    }
}

Write-Host "`nAll benchmarks and figures completed successfully!" -ForegroundColor Green
