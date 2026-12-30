# Screenshots: 8-bit and float rendering

All images were rendered on the CPU, except the D3D12 columns of images 8 and 9. "Old" in images 1 to 5, 8 and 9 is
unmodified Blend2D v0.21.3.

| Image | What it shows |
|---|---|
| [float-vs-8bit-1-scene.png](float-vs-8bit-1-scene.png) | An ordinary scene looks the same. 0.45% of the color values differ by more than 2 levels (maximum 31). |
| [float-vs-8bit-2-hdr.png](float-vs-8bit-2-hdr.png) | Colors brighter than white keep their hue when the exposure is reduced. In 8-bit they turn gray. |
| [float-vs-8bit-3-dark-gradients.png](float-vs-8bit-3-dark-gradients.png) | Dark gradients brightened 10 times: 62 steps across 920 pixels in 8-bit, 920 in float. |
| [float-vs-8bit-4-layers.png](float-vs-8bit-4-layers.png) | Up to 400 white layers at alpha 0.01: 8-bit gets stuck at 0.835, float reaches the exact 0.982. |
| [float-vs-8bit-5-fixed-bugs.png](float-vs-8bit-5-fixed-bugs.png) | Bugs in old 8-bit, our 8-bit and float (B14, B10, B16). The last row is B17, which was fixed after this image was made. |
| [float-vs-8bit-6-exr-graded.png](float-vs-8bit-6-exr-graded.png) | Half-float EXR export, graded afterwards, see below. |
| [float-vs-8bit-7-exr-shadows.png](float-vs-8bit-7-exr-shadows.png) | Part of image 6 at full size: banding in the shadows at +4 stops. |
| [float-vs-8bit-8-fixed-bugs-2.png](float-vs-8bit-8-fixed-bugs-2.png) | More bugs in old 8-bit, our 8-bit, D3D12 and float (B17 to B22). A8 targets on D3D12 are Task 6.19. |
| [float-vs-8bit-9-fixed-bugs-3.png](float-vs-8bit-9-fixed-bugs-3.png) | The fixes that images 5 and 8 don't show (B9, B11, B12, B13, B15). "Program crashes" was checked with v0.21.3. The last row is B23, which was only proposed when this image was made. |

## Half-float EXR, then graded (2026-12-29)

This is close to a VFX workflow:

1. Two 1920x800 layers were drawn in scene-linear float: a dark background, and a transparent title element with highlights
   up to 12 times white.
2. Both were exported with `BLImage::export_half()` and written as `.exr` files.
3. The files were read with the official OpenEXR library. Every pixel was exactly the float value rounded to a half-float.
4. The element was graded and composited over the background, then the result was graded. A film-like tone curve and sRGB
   were applied last.

The same steps with the 32-bit float pixels are the reference.

| Grade | Largest difference half / 32-bit float (10-bit levels) | Background steps: 8-bit | half | 32-bit float |
|---|---|---|---|---|
| None | 0.14 | 76 | 280 | 285 |
| Exposure -3 stops | 0.14 | 24 | 26 | 26 |
| Shadows +4 stops | 0.18 | 76 | 675 | 669 |
| Cool look, separate grade of the element | 1.53 | 76 | 379 | 383 |

"Background steps" are the distinct 10-bit colors in one column of the background. After rounding to 8 bits, half and 32-bit
float differ by 1 level at most. `export_half()` took about 0.6 ms per layer.

Limits of this test:

* The 8-bit version uses colors that are clamped and sRGB encoded, as in a usual 8-bit project. It blends in sRGB and clips
  the glow when alpha is divided out, so its glow looks dark. That difference is not only about precision.
* The grade was calculated by a Python script. The files were not opened in Nuke or Resolve.
* Blend2D has no EXR codec, it only provides the half-float pixels. A test program wrote the files, uncompressed.
