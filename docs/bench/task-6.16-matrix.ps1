$P = 'C:\Users\jim\AppData\Local\Temp\claude\s\835207028171\scratchpad\perf'
$B = 'C:\Users\jim\AppData\Local\Temp\claude\s\835207028171\scratchpad\ngpu_d3d12\demos'
$Out = "$P\run1"
New-Item -ItemType Directory -Force $Out | Out-Null
$apps = @(
    @{ name = 'manyrows'; exe = "$B\manyrows\Release\manyrows.exe"; args = ''; x = 0.5; y = 0.5 },
    @{ name = 'sketch'; exe = "$B\sketch\Release\sketch.exe"; args = '"D:\code\newui-gpu\demos\sketch\docs\examples\showcase.svg"'; x = 0.4; y = 0.5 }
)
$sizes = @(@(1200, 800), @(1920, 1080))
foreach ($round in 1, 2) {
    foreach ($app in $apps) {
        foreach ($size in $sizes) {
            foreach ($scenario in 'scroll', 'hover', 'resize') {
                foreach ($backend in 'gdi', 'dxgi', 'd3d12') {
                    $csv = "$Out\{0}-{1}x{2}-{3}-{4}-r{5}.csv" -f $app.name, $size[0], $size[1], $scenario, $backend, $round
                    try {
                        & "$P\drive.ps1" -Exe $app.exe -AppArgs $app.args -Backend $backend -Width $size[0] -Height $size[1] `
                            -Scenario $scenario -Csv $csv -PointX $app.x -PointY $app.y
                    } catch { "FAILED $csv : $_" }
                }
            }
        }
    }
}
"done"
