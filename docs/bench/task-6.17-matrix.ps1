param([string[]]$Builds = @('before', 'fix1'), [string]$OutName = 'ab1', [string[]]$Backends = @('gdi', 'dxgi', 'd3d12'))
# Task 6.17 A/B: newui builds interleaved, scroll (manyrows) / pan (sketch), two sizes, two paces, 2 rounds.
# $P holds task-6.16-drive.ps1 as drive.ps1; $R\<build>\{manyrows,sketch}\ hold copies of the Release demo folders.
# Run A: -Builds before,fix1 ; run B: -Builds fix1,fix12 -OutName ab2 -Backends d3d12. Analysis: task-6.17-analyze.py.
$P = 'C:\Users\jim\AppData\Local\Temp\claude\s\835207028171\scratchpad\perf'
$R = 'C:\Users\jim\AppData\Local\Temp\claude\s\835207028171\scratchpad\perf617'
$Out = "$R\$OutName"
New-Item -ItemType Directory -Force $Out | Out-Null
$apps = @(
    @{ name = 'manyrows'; exe = 'manyrows\manyrows.exe'; args = ''; x = 0.5 },
    @{ name = 'sketch'; exe = 'sketch\sketch.exe'; args = '"D:\code\newui-gpu\demos\sketch\docs\examples\showcase.svg"'; x = 0.4 }
)
$sizes = @(@(1200, 800), @(1920, 1080))
foreach ($round in 1, 2) {
    foreach ($app in $apps) {
        foreach ($size in $sizes) {
            foreach ($step in 10, 16) {
                foreach ($backend in $Backends) {
                    foreach ($build in $Builds) {
                        $name = "{0}-{1}x{2}-step{3}-{4}-{5}-r{6}" -f $app.name, $size[0], $size[1], $step, $backend, $build, $round
                        $smi = Start-Process nvidia-smi -ArgumentList '--query-gpu=clocks.sm', '--format=csv,noheader,nounits', '-lms', '100' `
                            -RedirectStandardOutput "$Out\$name.clk" -PassThru -WindowStyle Hidden
                        try {
                            & "$P\drive.ps1" -Exe "$R\$build\$($app.exe)" -AppArgs $app.args -Backend $backend -Width $size[0] -Height $size[1] `
                                -Scenario scroll -Csv "$Out\$name.csv" -PointX $app.x -StepMs $step
                        } catch { "FAILED $name : $_" }
                        Stop-Process -Id $smi.Id -Force
                    }
                }
            }
        }
    }
}
"done"
