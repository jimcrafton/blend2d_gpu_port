# Task 6.18: Direct2D vs the D3D12 context (and the CPU raster context, from bl_bench_d3d12).
# 3 interleaved rounds x (back to back, --interval=1 ~ 16 ms pace) x 7 workloads x 3 runs: bl_bench_d3d12, bl_bench_d2d
# with DrawText per label (d2d) and with cached text layouts (d2dc). nvidia-smi SM clock sampled every 100 ms during
# each run. Usage: task-6.18-matrix.ps1 <bin dir> <out dir>
param([string]$Bin, [string]$Out)
New-Item -ItemType Directory -Force $Out | Out-Null
$workloads = 'rects-aligned', 'text-labels', 'icons-32', 'ui-frame', 'ui-frame-cleared', 'ui-dirty-row', 'large-paths'
$runs = @(
    @{ Name = 'd3d12'; Exe = 'bl_bench_d3d12.exe'; Args = @() },
    @{ Name = 'd2d'  ; Exe = 'bl_bench_d2d.exe'  ; Args = @('--text=draw') },
    @{ Name = 'd2dc' ; Exe = 'bl_bench_d2d.exe'  ; Args = @('--text=cached') }
)
Push-Location $Bin
foreach ($round in 1, 2, 3) {
    foreach ($iv in 0, 1) {
        foreach ($w in $workloads) {
            foreach ($r in $runs) {
                $name = "$($r.Name)-$w-iv$iv-r$round"
                $smi = Start-Process nvidia-smi -ArgumentList '--query-gpu=clocks.sm', '--format=csv,noheader,nounits', '-lms', '100' `
                    -RedirectStandardOutput "$Out\$name.clk" -PassThru -WindowStyle Hidden
                & ".\$($r.Exe)" @($r.Args) --workload=$w --frames=60 --warmup=10 --interval=$iv --csv="$Out\$name.csv" | Out-Null
                Stop-Process -Id $smi.Id -Force
                Start-Sleep -Seconds 1
            }
        }
    }
}
Pop-Location
"done"
