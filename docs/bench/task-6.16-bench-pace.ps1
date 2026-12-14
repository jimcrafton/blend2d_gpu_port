$on = 'C:\Users\jim\AppData\Local\Temp\claude\s\130084080337\scratchpad\on'
$P = 'C:\Users\jim\AppData\Local\Temp\claude\s\835207028171\scratchpad\perf\pace'
New-Item -ItemType Directory -Force $P | Out-Null
$e = Get-ChildItem $on -Recurse -Filter bl_bench_d3d12.exe | Select-Object -First 1
Push-Location $e.DirectoryName
foreach ($round in 1, 2) {
    foreach ($iv in 33, 16, 7, 4, 2, 1, 0) {
        foreach ($w in 'ui-frame', 'large-strokes') {
            $smi = Start-Process nvidia-smi -ArgumentList '--query-gpu=clocks.sm', '--format=csv,noheader,nounits', '-lms', '100' `
                -RedirectStandardOutput "$P\$w-iv$iv-r$round.clk" -PassThru -WindowStyle Hidden
            $sw = [Diagnostics.Stopwatch]::StartNew()
            & $e.FullName --workload=$w --frames=200 --warmup=20 --interval=$iv --csv="$P\$w-iv$iv-r$round.csv" | Out-Null
            $sw.Stop()
            Stop-Process -Id $smi.Id -Force
            Set-Content "$P\$w-iv$iv-r$round.wall" $sw.Elapsed.TotalMilliseconds
            Start-Sleep -Seconds 2
        }
    }
}
Pop-Location
"done"
