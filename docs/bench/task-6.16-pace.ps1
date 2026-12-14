$P = 'C:\Users\jim\AppData\Local\Temp\claude\s\835207028171\scratchpad\perf'
$B = 'C:\Users\jim\AppData\Local\Temp\claude\s\835207028171\scratchpad\ngpu_d3d12\demos'
$Out = "$P\fps60"
New-Item -ItemType Directory -Force $Out | Out-Null
$apps = @(
    @{ name = 'manyrows'; exe = "$B\manyrows\Release\manyrows.exe"; args = ''; x = 0.5 },
    @{ name = 'sketch'; exe = "$B\sketch\Release\sketch.exe"; args = '"D:\code\newui-gpu\demos\sketch\docs\examples\showcase.svg"'; x = 0.4 }
)
foreach ($round in 1, 2) {
    foreach ($app in $apps) {
        foreach ($step in 10, 16) {
            foreach ($backend in 'gdi', 'dxgi', 'd3d12') {
                $name = "{0}-step{1}-{2}-r{3}" -f $app.name, $step, $backend, $round
                $smi = Start-Process nvidia-smi -ArgumentList '--query-gpu=clocks.sm', '--format=csv,noheader,nounits', '-lms', '100' `
                    -RedirectStandardOutput "$Out\$name.clk" -PassThru -WindowStyle Hidden
                $sw = [Diagnostics.Stopwatch]::StartNew()
                & "$P\drive.ps1" -Exe $app.exe -AppArgs $app.args -Backend $backend -Width 1200 -Height 800 -Scenario scroll `
                    -Csv "$Out\$name.csv" -PointX $app.x -StepMs $step
                Stop-Process -Id $smi.Id -Force
            }
        }
    }
}
"done"
