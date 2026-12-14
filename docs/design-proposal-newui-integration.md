# Design proposal: running newui on the D3D12 backend (task 6.16)

Status: **approved 2026-12-13 with the six recommendations; steps 1-3 confirmed (ClearType: grayscale on the GPU for
now); step 4 measured (section 12, benchmark sections 13-15). Done 2026-12-14** ("close 6.16"): the follow-ups
became 6.17 (repaint clear) and 6.18 (Direct2D comparison), which ended the latency work. The newui work happens in `d:\code\newui-gpu` (branch
`gpu`, clean at `284ae1c` before step 2), not in `d:\code\newui`. Section 2 was read from `d:\code\newui`. Results:
step 1 section 9, step 2 section 10, step 3 section 11.

## 1. Goal

Until now the backend has been measured only on synthetic scenes (`bl_bench_d3d12`). This task renders real newui
windows through a `BLD3D12Surface` and presents the result directly from the GPU. It then measures frame times against
newui's two existing paths:
* GDI: the CPU renders and `BitBlt` presents.
* DXGI: the CPU renders, the dirty box is uploaded, and a D3D11 swap chain presents.

The answer decides whether the remaining performance work (stroke cache, fixed frame cost, text flattening) is worth
doing, and whether D3D12 should ever become newui's default.

The work is in two repositories: a small part in Blend2D (this one) and most of it in `d:\code\newui`.

## 2. How newui paints and presents today

Read from `d:\code\newui` at commit `af11383`, which has uncommitted changes in `rootview.cpp/.h`, `controls.*` and `text*`.

* **Repaint** (`src/rootview.cpp` `RootView::repaint()`, line 342) draws into the `BLImage` that the
  `PresentSurface` owns. It uses two contexts per repaint:
  1. a blanking context: `clip_to_rect(region)` + `clear_all()`;
  2. `paintTree()` (line 384), a new `BLContext ctx(image)` that clips to the dirty region and paints the tree.

  Then `presentRepaintedBuffer()` hands the dirty rect to the surface.
* **Presenting** (`include/newui/presentsurface.h`) is chosen per RootView by `NEWUI_PRESENT=gdi|dxgi`; GDI is the
  default.
  * `GdiPresentSurface` uses a DIB and `BitBlt` on `WM_PAINT`.
  * `DxgiPresentSurface` (`src/dxgipresentsurface.cpp`) uses **D3D11**. On every present it uploads the dirty box
    of the CPU image into a `B8G8R8A8_UNORM` texture (`UpdateSubresource`), copies the whole texture to a
    `FLIP_DISCARD` back buffer (`CopyResource`) and calls `Present1(0, 0)`. It falls back to GDI by itself when
    there is no hardware device, only WARP is available, swap-chain creation fails, or the device is lost twice.
* **Code that reads the pixels of the image:**
  * automation screenshots (`src/automation.cpp:483` `getImageBuffer().write_to_file`);
  * `Frame::renderAllViewsToFile` (`src/frame.cpp:19`);
  * `verifyPrunedRepaint` (`NEWUI_VERIFY_REPAINT`, a debug check that compares a dirty repaint with a full one, limit
    2 levels);
  * `PopupTool`, which blits its image into an underlay and presents through `UpdateLayeredWindow`, so it needs CPU
    pixels.
* **Code that draws into the image outside the tree:** only `PopupTool::onRootRedrawNeeded`, which is a
  `clear_all()`. The public `getImageBuffer()` documents this as allowed.
* **Themed views** draw with GDI into their own `BeginBufferedPaint` buffer and then `blit_image()` it. That already
  works on the GPU (6.8, with the image cache from 6.11). No readback is needed.
* **Blend2D** is vendored as **0.21.2**, a static build via `add_subdirectory(3rdparty/blend2d)` in `CMakeLists.txt`
  line 48, without the D3D12 code. This fork is based on 0.21.3.

## 3. What is in the way

| # | Problem | Why |
|---|---|---|
| 1 | newui builds an upstream Blend2D | It needs this fork, built with `BL_BUILD_OPT_GPU_D3D12=ON` (dxc at build time, links `d3d12`/`dxgi`). |
| 2 | Presenting a D3D12 target | newui's swap chain is D3D11, and the surface target is `R32_UINT`, which cannot be copied into a `B8G8R8A8_UNORM` back buffer with `CopyResource` because the two formats are in different families. |
| 3 | Code that needs CPU pixels | Screenshots, automation, the repaint verifier and `PopupTool`. The surface has no readback API (6.6 left out `read_rect`). |
| 4 | A refused draw is silent | newui ignores `BLResult`. A draw the backend refuses would simply be missing on screen. |
| 5 | Lost device | `DxgiPresentSurface` re-uploads its CPU copy. A GPU target has no CPU copy, so the content is gone and the whole window must be repainted. How Blend2D reports a removed device has never been tested. |
| 6 | Memory per window | A surface reserves about 256 MB (two 128 MB transient rings). newui has one RootView per HWND: frames, hosted RootViews and popups. |
| 7 | Two contexts per repaint | Each `end()` submits a batch. The cost of beginning a context on a surface was never measured (6.6 "Not done"). |
| 8 | Accuracy vs the CPU | Fills are within 5 levels and strokes within 7. At newui's default flatten tolerance (0.2) the bench shows 10-35 levels on curves and text (audit section 3). A GPU frame cannot be compared with a CPU frame at newui's 2-level limit. |

## 4. Proposed design

### 4.1 Blend2D side: two new functions on the surface (step 1)

* **`bl_d3d12_surface_copy_to_resource(surface, resource, state_before, state_after)`**
  (C++ `BLD3D12Surface::copy_to_resource`).
  * Records the whole target into a caller's `B8G8R8A8_UNORM` texture of the same size (a swap-chain back buffer),
    with the barriers into and out of `state_before`/`state_after`, then submits.
  * The format change goes through a buffer in the default heap: `CopyTextureRegion` from the target to a placed
    footprint (`R32_UINT`), then from the footprint into the destination (`B8G8R8A8_UNORM`). Both are 4 bytes per
    pixel, so the rows are identical. No shader is needed.
  * Cost: two copies of `w*h*4` bytes on the GPU (8 MB each at 1920x1080).
  * It doesn't wait. The caller presents on the same queue, which orders the present after the copy.
* **`bl_d3d12_surface_read_rect(surface, rect, image)`** (C++ `read_rect`).
  * Waits for the queue, then reads a rectangle into a `PRGB32` `BLImage` using the readback code that image-based
    contexts already use (`d3d12readback.cpp`).
  * It is slow (a full wait), and meant for screenshots, automation and the verifier, not for frames.
* **Lost device:** step 1 also tests a removed device (`ID3D12Device5::RemoveDevice`) and documents what `flush()`,
  `end()` and the two new functions return, so newui knows when to rebuild. Any `BLResult` mapping that this needs is
  added there.
* **Tests:** new cases in `d3d12surface_test.cpp`:
  * copy into a `B8G8R8A8` texture, then read that back and compare it with the CPU: must be identical to the target;
  * `read_rect` against the CPU, including partial rects and rects outside the target (`INVALID_VALUE`);
  * bad arguments;
  * a busy surface;
  * the removed-device codes.
* **Flag OFF:** both functions return `NOT_IMPLEMENTED`, as the rest of the surface API does.

### 4.2 newui side (step 2)

* **Build:** a CMake cache variable `NEWUI_BLEND2D_DIR`.
  * It defaults to the vendored `3rdparty/blend2d`, so nothing changes for a normal build.
  * Pointing it at `D:/code/blend2d` builds the fork with `BL_BUILD_OPT_GPU_D3D12=ON`, still static.
  * `NEWUI_HAS_D3D12` is defined only in that case. Every D3D12 file is compiled only under it.
* **`D3D12PresentSurface`** (new `include/newui/d3d12presentsurface.h`, `src/d3d12presentsurface.cpp`, registered in
  newui's `CMakeLists.txt`), chosen with `NEWUI_PRESENT=d3d12` / `PresentBackend::D3D12`.
  * Creates a hardware D3D12 device and queue (WARP is refused, as `DxgiPresentSurface` refuses it).
  * Creates a `FLIP_DISCARD` `B8G8R8A8_UNORM` swap chain with 2 buffers on that queue, using the same flags as
    today's DXGI path.
  * Creates a `BLD3D12Surface` that adopts the same device and queue.
  * `present()`: `copy_to_resource(back buffer, PRESENT, PRESENT)`, then `Present1(0, 0)`.
  * `resize()`: `ResizeBuffers` plus `surface.resize()`. The contents are undefined afterwards, but a resize repaints
    the whole window anyway.
* **Fallback:** if creating the surface fails (no Shader Model 6.0 or wave operations, only WARP, any error), it
  falls back to `DxgiPresentSurface`, which can itself fall back to GDI. The reason goes into `fallbackReason()` and
  the debugger output, as today. A lost device gets one rebuild plus a full repaint; a second loss falls back.
* **RootView:** `PresentSurface` gains `virtual BLResult beginContext(BLContext& ctx)`.
  * The default is `ctx.begin(image())`; the D3D12 surface uses `ctx.begin(surface)`.
  * `repaint()` and `paintTree()` call it instead of `BLContext ctx(image)`.
  * `paintTree()` takes the context's target from its caller, so `verifyPrunedRepaint()` can still paint its
    reference into a CPU image.
  * Nothing else in the tree changes. Every view keeps receiving a `BLContext&`.
* **`image()` / `getImageBuffer()` on the D3D12 surface** return a snapshot read with `read_rect` when asked for.
  * Screenshots, automation and `renderAllViewsToFile` keep working unchanged.
  * Drawing into the snapshot has no effect on screen. This is documented on `getImageBuffer()`.
* **Only top-level `Frame` RootViews use D3D12** in this task. `PopupTool`s keep their CPU surface (layered windows
  need CPU pixels). Hosted RootViews stay on CPU, which also caps the memory at one surface per frame window
  (problem 6). Smaller rings are left for later (decision 5).

### 4.3 Checking it is right (step 3)

* `NEWUI_VERIFY_GPU=1` (debug aid, off by default). After each repaint of a D3D12 RootView it:
  1. paints the same tree into a CPU image, at flatten tolerance 0.01 on both sides;
  2. reads the GPU frame back with `read_rect`;
  3. logs the maximum difference and the number of pixels over 8 levels to the debugger output.

  A missing control or a refused draw shows up as a large area. The usual AA rounding shows up as a few levels on
  edges.
* In the same mode, failed draws are logged: a non-success result from `fill_*`/`stroke_*`/`blit_*`. This is a
  debug-only wrapper around `BLContext` calls in `paintTree`, or, if that is too invasive, the result of `end()`
  plus the bench's diff. The choice of wrapper is settled while building.
* newui's own suite runs as normal (`newui_tests`, twice per its CLAUDE.md), once with the default backend and once
  with `NEWUI_PRESENT=d3d12`. About 10 of its 58 test files repaint real windows (`test_rootview.cpp`,
  `test_popuptool.cpp`, `test_automation.cpp`, ...).
* A new `test_d3d12presentsurface.cpp` follows `test_dxgipresentsurface.cpp` and `presentsurface_test_helpers.h`. It
  covers creation, resize, the fallback reasons, the snapshot `image()` and a present against a CPU render.
* The verifier also runs on the demos and examples: `newui_app`, `demos/manyrows`, `demos/sketch` and the
  `examples/*` that open windows.

### 4.4 Measuring it (step 4)

* `NEWUI_PROFILE_REPAINT=<file.csv>` (opt-in) writes one row per repaint with these columns:
  * backend;
  * region size;
  * wall time of the repaint, from blanking to the return of `present()`;
  * for D3D12, the surface profiler's GPU time (`bl_d3d12_surface_get_profile`, 6.9).
* Scenes, each with the three backends (GDI, DXGI, D3D12) and the median of at least 30 frames after a warm-up:

| Scene | Why |
|---|---|
| `newui_app`, full repaint, 1280x800 and 1920x1080 | ordinary window, mostly text and controls (like the bench's ui-frame / ui-frame-dpi) |
| a hover repaint of one control (dirty region) | the common case; the bench's ui-dirty-row was slower on the GPU (0.16 vs 0.10 ms) |
| `demos/manyrows` scrolling | many rows of text per frame |
| `demos/sketch` with many paths, pan and zoom | heavy vector content, where the GPU is strongest |
| resize drag | surface resize cost |

* Results go into a new `docs/benchmark-newui.md` with the CSVs under `docs/bench/`.
* Expectation, from the bench: full repaints of large windows should be faster on the GPU, and small hover repaints
  may be slower. The fixed frame cost (about 0.35 ms) may exceed a 0.1 ms CPU repaint. The measurement decides;
  nothing will be tuned in this task.

## 5. Steps (stop and confirm after each)

1. **Blend2D:** `copy_to_resource`, `read_rect` and the lost-device codes, with tests; all suites flag ON and OFF.
2. **newui:**
   * the build switch;
   * `D3D12PresentSurface`;
   * `beginContext`;
   * the snapshot `image()`;
   * the fallback.

   newui builds both ways, and its tests pass twice.
3. **newui:** the verifier and the failed-draw log; run the demos and examples and report what differs, with
   screenshots (CPU | GPU | difference, like 6.15).
4. **Measurements** and `docs/benchmark-newui.md`. Then a decision with you about what comes next: the default
   backend, a stroke cache, or the fixed frame cost.

## 6. Decisions

1. **Where the work happens.** Do I edit `d:\code\newui` as part of this task? That repository has uncommitted
   changes in `rootview.cpp/.h`, `controls.*` and `text*`, and step 2 edits `rootview.*`.
   **Recommended:** yes, after you commit or stash that work, following newui's CLAUDE.md (its conventions, its
   `build/` tree, updating `HANDOFF.md`). You do all source control in both repositories.
2. **How newui gets the fork.** **Recommended:** the `NEWUI_BLEND2D_DIR` cache variable (4.2), so the vendored copy
   stays the default. The alternative is replacing `3rdparty/blend2d` with the fork.
3. **Presenting.**
   * **Recommended:** a D3D12 swap chain on the surface's queue plus the new `copy_to_resource` (4.1). One queue,
     no cross-API fences, and newui never needs to know the target's format.
   * Alternatives:
     * (b) keep newui's D3D11 swap chain and share the target through a shared handle, synchronised with fences;
       this means no Blend2D change, but interop and synchronisation across two APIs.
     * (c) newui records the copy itself, which means newui has to know about `R32_UINT` and the buffer bounce.
4. **Reading pixels.** **Recommended:** add `read_rect` and make the D3D12 surface's `image()` a read-only snapshot
   (4.2). The alternative is to paint a CPU copy for screenshots, but then screenshots would not show the GPU output.
5. **Memory per window.** **Recommended:** D3D12 only for top-level frames in this task, and measure the memory.
   Configurable ring sizes (through the reserved field of `BLD3D12SurfaceCreateInfo`) would depart from the fixed
   128 MB rings in this repository's CLAUDE.md, so that waits for a measured need.
6. **Default backend.** **Recommended:** opt-in only (`NEWUI_PRESENT=d3d12`); GDI stays the default until step 4's
   numbers are in.

## 7. Not in this task

* Making D3D12 the default.
* GPU surfaces for popups or hosted RootViews.
* Sharing one device or ring set across windows.
* Tuning anything the measurements show (it comes afterwards, as its own task).
* Partial presents (`Present1` dirty rects; newui's DXGI path dropped them after `DXGI_ERROR_INVALID_CALL`).
* HDR or other swap-chain formats.

## 8. Tracker

On approval: a new row **6.16 "newui integration: D3D12 present surface + measurements"** (Phase 6, High,
Not Started -> In Progress), and a plan.md section 7 entry. The Summary formulas count the new row automatically; the
Notes snapshot is updated.

## 9. Step 1 results (built 2026-12-13)

**Code** (Blend2D only):
* `bl_d3d12_surface_copy_to_resource()` / `BLD3D12Surface::copy_to_resource(resource, state_before, state_after)`
  (`d3d12surface.cpp`):
  * Accepts a 2D texture of the surface's device, of the target's size, with one sample, in
    `B8G8R8A8_UNORM` or `B8G8R8A8_TYPELESS`. Anything else is `INVALID_VALUE`; a busy surface is `INVALID_STATE`.
  * Records target -> copy buffer (`R32_UINT` footprint) -> destination (footprint in the destination's format), with
    barriers, and submits without waiting.
  * The copy buffer (`BLD3D12SurfaceImpl::copy_buffer`, DEFAULT heap, kept in `COMMON`) is created by the first call
    and released by `resize()`.
  * Checks `GetDeviceRemovedReason()` first, because nothing else in a non-waiting call would notice a removed device.
* `bl_d3d12_surface_read_rect()` / `read_rect(rect, image)` / `read_all(image)`:
  * Submits, retires every batch without taking the deferred result (an overflow is still reported by the next
    `flush()`), then reads the rect through the new `bl_d3d12_render_target_read_back_rect()` (`d3d12readback.cpp`).
    `read_back_raw` now calls it with the whole target.
  * The image is reused when it already is `rect.w x rect.h` PRGB32.
* **Removed device:**
  * `bl_d3d12_device_wait_value()` now returns `BL_ERROR_NO_DEVICE` when the fence completed at `UINT64_MAX` and
    `GetDeviceRemovedReason()` fails. Before, a removed device made every wait succeed silently.
  * `DXGI_ERROR_DEVICE_REMOVED/RESET/HUNG` map to `BL_ERROR_NO_DEVICE` in the three `result_from_hresult()` helpers.
* Public declarations in `context.h` and stubs in `context.cpp` (flag OFF: `NOT_IMPLEMENTED`).
* No new files, so `CMakeLists.txt` is unchanged.

**Tests:**
* `d3d12_surface` "read_rect and copy_to_resource (Task 6.16)", on a 150x90 surface (pitch padding):
  * four paint steps, each followed by copies into a UNORM texture (PRESENT -> PRESENT) and a TYPELESS texture
    (COPY_DEST, no barrier);
  * the copies are identical to `read_all` (0), `read_all` is identical to the internal read-back (0), and the
    difference against the CPU is at most 3 (limit 5);
  * a partial read equals the crop of the whole read; the image is reused; an A8 image is replaced;
  * bad rects, a wrong size, `R8G8B8A8`, a null resource and a never-created surface give `INVALID_VALUE`; a busy
    surface gives `INVALID_STATE`;
  * after a resize the copy works at the new size, and the old-size texture is refused.
* `bl_test_d3d12_device` case 4: a surface on an adopted `ID3D12Device5` works, then `RemoveDevice()`. Afterwards:

  | Call | Result |
  |---|---|
  | draw | `SUCCESS` (does not wait) |
  | `end()` | `SUCCESS` (does not wait) |
  | `flush(SYNC)` | `NO_DEVICE` |
  | `copy_to_resource` | `NO_DEVICE` |
  | `read_all` | `NO_DEVICE` |
  | `destroy` | `SUCCESS` |

  Nothing hangs. It is the last case of that executable, because D3D12 gives out one device per adapter, so a removal
  would break every later test in `bl_test_runner`.
* **Mutations:**
  * a copy one column short fails with 255;
  * a partial read that ignores x fails the crop check.

  Both were restored.
* **Suites:**
  * flag ON: `bl_test_runner`, `bl_test_context_d3d12` 18/0/0, `bl_test_d3d12_device`,
    `bl_test_context_simple`/`jit` (324)/`mt`;
  * flag OFF: `bl_test_runner`, simple, jit, mt.

  All pass.

**What newui must do with this (step 2):**
* Present with `copy_to_resource(back buffer, PRESENT, PRESENT)`, then `Present1`.
* Treat `BL_ERROR_NO_DEVICE` from it, from `read_rect`, or from `Present1`'s `DXGI_ERROR_DEVICE_REMOVED` as a lost
  device: destroy the surface, create a device, a queue, a swap chain and a surface again, then repaint the whole
  window.

## 10. Step 2 results (built 2026-12-13)

All in `d:\code\newui-gpu` (branch `gpu`). Nothing in Blend2D changed in this step.

**Build switch** (root `CMakeLists.txt`):
* Cache variable `NEWUI_BLEND2D_DIR`, default `3rdparty/blend2d`. When that tree has `blend2d/d3d12/`:
  * `NEWUI_HAS_D3D12` is ON and `BL_BUILD_OPT_GPU_D3D12` is forced ON;
  * asmjit comes from that tree's `3rdparty/asmjit`;
  * `d3d12presentsurface.*` is added to `newui`, `NEWUI_HAS_D3D12=1` is defined (PUBLIC) and `d3d12.lib` is linked;
  * `unittests/CMakeLists.txt` adds `test_d3d12presentsurface.cpp`.
* Configure prints `newui: Blend2D from <dir> (D3D12 backend: ON|OFF)`.
* **Found while building:** the fork is upstream 0.21.3, which requires `cxx_std_20` (PUBLIC) of everything that
  links it, while the vendored copy (0.21.2) requires C++17. Under MSVC, C++20 turns on `/permissive-`, and newui's
  headers don't compile with it (two-phase lookup in `delegate.h` and `reflection.h` templates). Fix: `newui` adds
  `/permissive` (PUBLIC), only in the D3D12 configuration. C++20 also brings STL4029 deprecation warnings
  (`std::atomic_load` on `shared_ptr` in `delegate.h`). They are warnings only.

**`PresentSurface`** (`presentsurface.h/.cpp`):
* `PresentBackend::D3D12`. `parsePresentBackend` accepts `d3d12` (any case).
* `createPresentSurface(D3D12)` gives a `D3D12PresentSurface` under `NEWUI_HAS_D3D12`, otherwise a `DxgiPresentSurface`.
* New virtuals, with defaults that keep the CPU surfaces as they were:

  | Virtual | Default |
  |---|---|
  | `size()` | `image().size()` |
  | `beginContext(ctx)` | `ctx.begin(image())` |
  | `rendersOnGpu()` | `false` |
  | `takeContentLost()` | `false` |

**`D3D12PresentSurface`** (new `include/newui/d3d12presentsurface.h`, `src/d3d12presentsurface.cpp`):
* **Device:** the first hardware adapter by `EnumAdapterByGpuPreference(HIGH_PERFORMANCE)` that gives an FL 11_0
  device. Software adapters and vendor 0x1414 are skipped.
* **Resources:** its own queue, plus a fence and event used only for `waitIdle()`. A `BLD3D12Surface` adopts the device
  and queue.
* **Swap chain:** `FLIP_DISCARD`, `B8G8R8A8_UNORM`, 2 buffers, alpha IGNORE, on the same queue, with
  `MakeWindowAssociation(NO_WINDOW_CHANGES)`. It is created once there is a window, and rebuilt when the window changes.
* **`resize()`:**
  * resizes the surface and clears it, matching the CPU surfaces' "fresh buffer is transparent black";
  * then calls `waitIdle()` and `ResizeBuffers()`. If `ResizeBuffers()` fails, the swap chain is recreated.
* **`present()`:** `copy_to_resource(current back buffer, PRESENT, PRESENT)`, then `Present(0, 0)`. That is `Present`,
  not `Present1`: there is no partial present (section 7). The whole target is copied every time, because FLIP_DISCARD
  leaves the back buffer undefined.
* **`paint()`:** does nothing; DWM shows the last present.
* **`image()`:** `read_all()` into a snapshot on every call. On failure the snapshot is emptied, never left stale.
* **`size()`:** answers without a read-back.
* **Device loss** (`NO_DEVICE`, or `DEVICE_REMOVED/RESET/HUNG` from `Present`):
  * first loss: one rebuild, and `takeContentLost()` turns true;
  * second loss in a row: fallback.
* **Fallback** (no hardware device, surface creation fails, no swap chain for the window, present fails):
  * a `DxgiPresentSurface` takes over; it can itself fall back to GDI;
  * the reason goes to `fallbackReason()` and the debugger output;
  * `takeContentLost()` turns true, because the GPU pixels don't carry over;
  * it never retries D3D12.

**`RootView`** (`rootview.h/.cpp`):
* **`repaint()`:**
  * uses `surface_->size()`, and paints both the blank pass and the tree through `surface_->beginContext(ctx)`;
  * `paintTree(BLContext&, region, clip)` is new; the `BLImage&` overload calls it, and the verifier still uses that;
  * skips `verifyPrunedRepaint` when `rendersOnGpu()`, until the GPU verifier of step 3.
* **Content-loss repaint:** after `presentRepaintedBuffer()` and in `invalidate()`, `repaintIfContentLost()` calls
  `markDirty()` when the surface reports a loss.
* **Hosted RootViews:** the external-HWND constructor maps a D3D12 default to DXGI (decision 5).
  `setPresentBackend()` can still choose D3D12. `PopupTool` stays on GDI.
* **Docs:** the `getImageBuffer()` doc says that under D3D12 it is a read-only snapshot.

**Examples:** `presentbackend1` (accepts and prints `d3d12`) and `crossthread1` print "D3D12" instead of calling it "GDI".

**Tests** (`unittests/test_d3d12presentsurface.cpp`, 15 tests). Each test skips, with the fallback reason, when no D3D12
device is usable.
* **Without a window:**
  * starts invalid;
  * the target is zeroed and the snapshot is PRGB32;
  * drawing through `beginContext` shows in the snapshot, and drawing into the snapshot doesn't reach the GPU;
  * content persists across contexts (dirty-rect style);
  * non-positive sizes;
  * release twice, then reuse;
  * resize clears and isn't reported as a loss.
* **On screen** (`PrintWindow(PW_RENDERFULLCONTENT)`, like the DXGI tests):
  * a presented frame shows up;
  * 5 colours in a row, more frames than buffers;
  * a resize sequence down to 1x1 and up to 300x200;
  * moving to another window.
* **Fallback:** a window no swap chain can be made for falls back, reports the loss once, and keeps working on the CPU.
* **Selection:**
  * parsing;
  * with the default set to D3D12, a Frame-style RootView gets D3D12, a hosted one DXGI, a PopupTool GDI.
* **RootView:** the same tree (a square and a translucent circle) in a D3D12 RootView and a GDI RootView. Colour
  channels are within 2, and the GPU target holds the square's colour.

**Mutations** (all restored; no `MUTATION`/`PROBE` text left):

| Mutation | Result |
|---|---|
| `present()` skips `copy_to_resource` | Caught: both on-screen content tests failed (the window stays black). |
| `repaint()` doesn't paint the tree | First version of the RootView test missed it: the root had no child, so both sides were empty. Added the child and an absolute pixel check, then caught. |

* **One unexplained pass:** the very first run with the present mutation passed. The rebuilt binary was dated after
  the edit. It failed on every run after the next rebuild, and that log was overwritten, so the first pass is most
  likely a stale binary, but that isn't proven.

**Curve edges differ at the default flatten tolerance:**
* Without a fixed flatten tolerance, the circle's antialiased edge differed by up to **19** levels between the CPU and
  D3D12 RootViews. The square was identical.
* That is the "two flatteners" difference Blend2D's own CPU-vs-D3D12 tests remove with tolerance 0.01 on both
  contexts. The test view sets 0.01 so it measures the integration, not the flatteners.
* A real newui window draws at the default 0.2, so rounded corners and circles **will** differ visibly from the CPU
  by that much. This is for step 3's verifier and screenshots, and for the step 4 decision.

**Builds and test runs** (Debug):

| Build | Result |
|---|---|
| Default (`build/`, vendored Blend2D, D3D12 OFF) | `newui_tests` 2043 pass twice. Identical to the unmodified baseline. |
| D3D12 (scratchpad tree, `-DNEWUI_BLEND2D_DIR=D:/code/blend2d`) | All 39 executables build except `example1`. `newui_tests` 2058 pass twice (2043 + the 15 new). |
| D3D12 tree with `NEWUI_PRESENT=d3d12` (every Frame-style RootView in the suite on the GPU) | 2056 pass. 2 expected failures, below. |

* **Same failure in every run, the baseline included:** `TextFoldingControl.TheMarkColumnWidensTheGutterAndIsOffByDefault`.
  The first baseline run also failed `RunLoopRegisterAction.MatchesHotkeyOnRealKeydownWithNoApplicationOrFrame`
  (flaky, it passed in the second run).
* **The 2 expected failures with `NEWUI_PRESENT=d3d12`:**
  * `RootViewPruning.PixelsOutsideTheDirtyRegionAreNeverTouched...` scribbles into `getImageBuffer()`, which is a
    snapshot under D3D12. All 15800 outside pixels count as touched (exactly 200x100 - 70x60). `wrongInside` is 0, so
    the pruned repaint still matches the full one.
  * `RootViewPruning.VerifyModeCatchesAChangeThatWasNeverInvalidated` fails because the verifier is skipped on GPU
    surfaces until step 3.
* **`example1` is broken before this change:** it fails the same way in the default tree. `_CRTDBG_MAP_ALLOC`'s
  `free(p)` macro meets `Component::free()`.
* **Build-counter artifact:** in a tree under `%TEMP%`, MSBuild's file tracker doesn't record the generated
  `version.h`. After incremental builds, `Version.MacrosAgreeWithVersionString` then sees two different build
  numbers. The `build/` tree records it (checked in the tlogs). It was cleared for the runs above by deleting
  `test_version.obj`.
* **Real app:** `presentbackend1 d3d12` ran for 5 s and printed `presenting via D3D12, repaint mode dirty`. It was
  stopped by its process id.

**Left for step 3:**
* the GPU-vs-CPU verifier, with a decision on the flatten-tolerance difference;
* the failed-draw log;
* demos and examples with screenshots;
* the two `RootViewPruning` tests under D3D12. They need either the verifier, or a test-side way to write into the
  target.

## 11. Step 3 results (built 2026-12-13)

Step 2 was confirmed ("step 2 confirmed, build 6.16 step 3").

### Blend2D: `accumulated_error_flags` on the D3D12 context

This is how the failed-draw log was settled (4.3 left the choice open). The alternatives were wrapping every
`BLContext` call in newui's views, or only `end()` plus a diff.

* **Implementation:**
  * `BLD3D12ContextImpl::accumulated_error_flags`.
  * Every draw, clear and flush entry point of the vtable is wrapped by a compile-time
    `ErrorAccumulator<&fn>::call` (`d3d12context.cpp`). The entry points themselves are unchanged.
  * A failure is mapped to `BLContextErrorFlags` the way the raster context's `WorkData::accumulate_error()` does.
  * A new `get_property_impl` answers `accumulated_error_flags`, including a failure the GPU found that the next
    `flush()` will report (`deferred_result`, peeked).
* **Deliberate difference, found by the test:** the raster context only accumulates failures of asynchronous
  rendering. A draw that returns an error sets no flag there (measured: all zero). The D3D12 context also records
  the failures its calls return, because newui's views ignore results. This is documented on
  `BLContext::accumulated_error_flags()` in `context.h`.
* **Test:** new `d3d12_context` section. The same calls run on both contexts:

  | Step | D3D12 flags | CPU flags |
  |---|---|---|
  | fresh | 0 | 0 |
  | successful draws | 0 | 0 |
  | scaled `fill_mask` | `UNKNOWN_ERROR` | 0 |
  | uninitialized font | `+ INVALID_FONT` | 0 |
  | further draws, `flush(SYNC)` | kept | 0 |

  A new context starts at 0.
* **Mutation:** with the recording removed, the test fails. Restored.
* **Suites:** flag ON `bl_test_runner`, `bl_test_context_d3d12` 18/0/0, `bl_test_d3d12_device`,
  `bl_test_context_simple`/`jit` (324)/`mt`; flag OFF runner, simple, jit, mt. All pass.

### newui-gpu: the GPU frame check (`NEWUI_VERIFY_GPU`)

* **Environment:** `NEWUI_VERIFY_GPU` = `0` or unset (off), `1` (on), or a folder (on, and each RootView writes its
  worst frame so far there as `<name>-cpu.png`, `-gpu.png` and `-diff.png`, the difference 8x).
  `defaultVerifyGpu()` / `setDefaultVerifyGpu()`, plus a protected per-instance `setVerifyGpu()`.
* **What it does:** after each repaint of a GPU RootView, the whole tree is rendered on the CPU into PRGB32. The
  GPU frame is read back (`image()`). Max difference, pixels over `kGpuVerifyTolerance` (8) and their box are
  computed. Every frame goes to the debugger's output; a mismatch also goes to stderr. Counters:
  `gpuVerifiedFrames()`, `gpuVerifyMismatches()`, `lastGpuVerifyMaxDiff()`.
* **Flatten tolerance (the decision left open in step 2):** while checking, both sides draw at 0.01.
  * Measured with the GPU side left at the default (a mutation): max 30 on a circle and a round rect, against 0.01
    on the CPU.
  * The tolerance only changes in check mode. Normal GPU frames stay at the default.
* **It replaces the CPU pruning check on GPU surfaces:** with `NEWUI_VERIFY_REPAINT` on, a pruned GPU repaint is
  checked this way, and a mismatch also counts in `repaintVerifyMismatches()`. The whole frame is compared, so
  stale pixels are caught as well.
* **Failed draws:**
  * `paintTree()` now returns `ctx.accumulated_error_flags()`, read before `end()`, and `lastPaintErrorFlags()`
    keeps it.
  * With the check on, a non-zero value, or a context that couldn't begin, is reported.
  * The vendored Blend2D 0.21.2 has the same API, so the default build is unaffected.
* **Tests:**
  * 4 new in `test_d3d12presentsurface.cpp` (`RootViewGpuFrameCheck`):
    * a frame with curves at the default tolerance passes;
    * a view that paints red on D3D12 and blue on the CPU is reported (max 255);
    * a refused draw shows `UNKNOWN_ERROR`;
    * the check is off by default and never runs on a CPU surface.
  * `test_rootview.cpp`:
    * `PixelsOutsideTheDirtyRegionAreNeverTouched...` skips on D3D12, because it writes into the snapshot;
    * the prune fixture and a repaint benchmark switch the GPU check off, like the CPU check, because it inflates
      paint counts and timings.
* **Mutation:** leaving the GPU side at the default tolerance fails the curves test (max 30). Restored.

### Builds and runs (Debug)

| Run | Result |
|---|---|
| Default build (`build/`) | 2043 pass, twice |
| D3D12 build | 2062 pass, twice |
| D3D12, `NEWUI_PRESENT=d3d12` | 2061 pass (+1 skipped) |
| D3D12, `NEWUI_PRESENT=d3d12` + `NEWUI_VERIFY_GPU=1` | 2061 pass |

* Every run also has the known `TextFoldingControl` failure.
* In the step 2 runs with `NEWUI_PRESENT=d3d12`, both `RootViewPruning` tests failed. Now one passes through the GPU
  check, and the other is skipped.
* With every GPU repaint of the suite checked, the check reported exactly 3 frames. All 3 are deliberate: the
  diverging-view test, `VerifyModeCatchesAChangeThatWasNeverInvalidated`, and the refused-draw test.

**Build gotcha, and the step 2 "unexplained pass" explained:** MSBuild's file tracker ignores files under `%TEMP%`.
In the scratchpad tree, a change to `newui.lib` alone does not relink `newui_tests.exe`. This step's first mutation
run passed on a stale exe, exactly like step 2's. From then on, every exe was deleted before building.

### Demos and examples (`NEWUI_PRESENT=d3d12`, `NEWUI_VERIFY_GPU=<folder>`, about 5 s each, no interaction)

The images are in the scratchpad (`s3_shots\<app>\rootview-{cpu,gpu,diff}.png`). Not run: `clipboard1` and
`dragdrop1` (they could touch the clipboard), and `settings1` (it writes settings to `%APPDATA%`/`%PROGRAMDATA%`).

| App | Checked | Reports | What differs |
|---|---|---|---|
| sketch | yes | 3 | DirectWrite text in the panels, max 155 (ClearType, below) |
| controls1 | yes | 1 | TextField / TextControl text, max 155 |
| binding1, uiinputmanager1 | yes | 1 each | DirectWrite text, max 155 |
| loadcoloreditor1 | yes | 2 | text, max 12 |
| manyrows, manyrows_lite | yes | 7 / 3 | the status bar's "paint x / y / z ms" label: it measures the paint itself, so the CPU reference shows another number. A false positive; the grid matches. |
| command1, custom_text_rndr, directwrite1, imagefill1, layout1, loaddialog1, mvc1, popuptool1, presentbackend1, shapes1, shapes2, themes1 | yes | 0 | nothing over 8 |
| crossthread1 | no | - | a hosted RootView, so DXGI by design |
| svgimage1, swapchain1, swapchain2 | no | - | open, but no D3D12 RootView frame was checked (not investigated) |
| newui_app, animation1, delegates1, fonts1, idletasks1, overlay1, properties1, reflection1, reflection2 | - | - | finish by themselves (console output). `overlay1` can't load `Resources/overl1ay1.newui`; the same happens on GDI. |

No draw failed in any app.

**Finding: ClearType text on a GPU target.**
* newui's DirectWrite `TextRenderer::drawLayouts` draws ClearType text onto a copy of the pixels already under it,
  read from `ctx.target_image()`.
* A D3D12 context has no target image, so the renderer takes its own fallback: grayscale antialiasing on a
  transparent bitmap. That fallback is what text over see-through backgrounds gets today.
* So under D3D12, TextField / TextControl / DirectWrite text is grayscale instead of ClearType. At 1x the
  screenshots look the same, but the subpixel colour is gone. It's the source of every max-155 report.

Options, for you to decide:
1. Accept grayscale on the GPU. **Recommended for now**, until step 4's numbers decide whether D3D12 matters.
2. Read the backdrop back from the GPU (`read_rect`) before each text draw. Correct, but it waits for the GPU once
   per text draw, which defeats the point.
3. Have the text renderer use ClearType when the background under the text is a known opaque colour (a text
   field's own fill), drawn on a bitmap filled with that colour. That's a newui change and doesn't need the
   backdrop.
4. LCD (per-channel) coverage masks in Blend2D: a larger change, on both the CPU and D3D12 sides.

**Confirmed 2026-12-13** ("yes", answering "start step 4? that confirms step 3; ClearType option 1 unless you choose
another"). ClearType: option 1, grayscale on the GPU for now. The manyrows timing label stays a known false positive;
a per-view opt-out from the check was not added.

## 12. Step 4 measurements, first run (2026-12-13)

**What was added to measure:**
* `NEWUI_PROFILE_REPAINT=<file>` (newui-gpu, `rootview.cpp`). Every repaint appends a CSV line with these columns:
  * `paint`: blank, `onRedrawNeeded` and the tree. On D3D12 this is recording and submitting.
  * `present`: `presentRepaintedBuffer()` plus a synchronous `UpdateWindow`, so GDI's blit counts.
  * `gpu_wait`: until the GPU has finished, via the new `PresentSurface::waitForGpu()`. D3D12 waits on its fence,
    DXGI on a D3D11 event query, and GDI doesn't wait.
* The file is opened with shared access. Nothing changes when the variable is unset.

**How it was run:**
* Release build, the same binaries for all three backends. Machine: Ryzen 9 7900X, RTX 4070 Ti SUPER.
* A driver posts window messages (no `SendInput`) to each app:
  * scroll: 150 wheel notches 16 ms apart (pan, for sketch);
  * hover: 300 mouse moves;
  * resize: 40 size steps.
* Two window sizes, two rounds, backends alternated.
* sketch has `docs/examples/showcase.svg` open. Its zoom can't be driven: it reads Ctrl through `GetKeyState`.
* Scripts and data: `docs/bench/task-6.16-{drive.ps1,matrix.ps1,analyze.py}`, `task-6.16-newui-run1-csv.zip`,
  `task-6.16-newui-run1-summary.txt`.

**Medians, ms per repaint.** CPU = paint + present (what the UI thread spends); total adds the wait for the GPU:

| Case | GDI total | DXGI CPU / total | D3D12 CPU / total |
|---|---|---|---|
| manyrows scroll, 1200x800 (0.78 Mpx/frame) | 2.9-3.1 | 2.9 / 4.5-4.8 | 2.0 / 4.0-4.3 |
| manyrows scroll, 1920x1080 (1.78 Mpx) | 4.4 | 4.4 / 7.3 | 4.0-4.1 / 6.4-6.5 |
| manyrows resize, 1920x1080 | 5.4-5.5 | 5.6 / 8.2-9.7 | 5.4-5.5 / 7.5-7.8 |
| sketch pan, 1200x800 (0.57 Mpx) | 2.0 | 1.9 / 3.3 | 1.9 / 3.3 |
| sketch pan, 1920x1080 (1.50 Mpx) | 2.4 | 2.3 / 4.8 | 2.0 / 3.8 |
| sketch hover (tiny regions) | 0.48-0.51 | 0.5 / 1.2-1.3 | 0.7 / 1.3-1.4 |

**Reading:**
* **Every backend stays far below a 16.7 ms frame in these demos.** None of the differences is visible at 60 Hz.
* **With the GPU's work counted, GDI is fastest in every case.** D3D12 beats DXGI (newui's GPU-presenting default)
  in most cases.
* **UI-thread time:** D3D12 is clearly lower only for manyrows at 1200x800 (2.0 vs 2.9 ms, -31%). Elsewhere it ties
  or wins by about 10-15%.
* **D3D12 `paint` isn't much below the CPU rasterizer's.**
  * sketch: 1.8 ms on every backend, so rasterizing isn't where sketch's time goes.
  * manyrows: 1.9 vs 2.8 ms, and 2.6 vs 4.0-4.1 ms at 1920x1080.
* **The GPU wait per frame is 1.3-2.3 ms.** Blend2D's own `ui-frame` benchmark needed about 0.5 ms.
  * Hypothesis, not verified: newui draws all text through DirectWrite into a CPU bitmap and `blit_image`s it, so
    every text run is uploaded to the GPU each frame. That would explain both the wait and the small paint gain. The
    next measurement should count and time those uploads.
* **Present costs D3D12 1.4-1.8 ms at 1920x1080,** against 0.3-0.5 ms for GDI. That's the buffer bounce in
  `copy_to_resource`, worth a look.
* **Not usable from this run:**
  * manyrows hover: only 4-5 repaints at 1200x800 and none at 1920x1080. The moves didn't hit anything that
    highlights.
  * One GDI 1920x1080 scroll round coalesced to 56 repaints (p95 50 ms, an outlier). The other round is clean.

### 12.1 Where the GPU time goes (text-upload hypothesis checked, 2026-12-13)

Asked: "yes, check the text uploads".

**Added:**
* `PresentSurface::takeGpuFrameStats()`. On D3D12, the first call turns on Blend2D's debug profile
  (`d3d12profile_p.h`); each later call reads and resets it.
* With `NEWUI_PROFILE_REPAINT` set, the CSV gains these columns: draws, batches, groups, out-of-memory submits,
  upload KB, image-cache hits/misses, glyph-cache hits/misses, and GPU batch/flatten/bin/raster time.
* Data: `docs/bench/task-6.16-newui-gpu-counters-csv.zip`.

**Medians per repaint, D3D12, Release:**

| Case | draws | groups / batches | upload KB | image hit / miss | glyph hit / miss | GPU flatten / bin / raster / rest, ms |
|---|---|---|---|---|---|---|
| manyrows scroll, 1200x800 | 379 | 3 / 4 | 1677 | 10 / 0 | 2006 / 0 | 0.56 / 1.15 / 1.37 / 0.14 |
| manyrows scroll, 1920x1080 | 535 | 4 / 5 | 2338 | 10 / 0 | 2788 / 0 | 0.77 / 1.94 / 2.86 / 0.50 |
| sketch pan, 1200x800 | 65 | 2 / 3 | 158 | 34 / 0 | 140 / 0 | 0.09 / 0.62 / 0.54 / 0.09 |
| sketch pan, 1920x1080 | 78 | 2 / 3 | 198 | 34 / 0 | 183 / 0 | 0.11 / 0.87 / 1.20 / 0.37 |

**Result: the hypothesis is wrong.**
* No image is uploaded in any frame: 0 image-cache misses.
* sketch's DirectWrite text bitmaps hit the image cache (34 a frame).
* manyrows draws its cells as Blend2D glyph runs, all from the glyph cache.
* The upload bytes are path and draw data, not pixels.

**Where the time goes:**
* About 80-90% of the GPU time is the binning and fine raster passes of the compute rasterizer. It grows with the
  window area, because a scroll or pan repaints the whole window: 1.3 ms of GPU time at 1200x800 and 2.6 ms at
  1920x1080 for sketch; 3.2 ms and 6.1 ms for manyrows.
* So the D3D12 path loses to GDI here because of the rasterizer's own cost per full frame, not because of newui's
  text.
* Two newui-side costs to note:
  * `RootView::repaint()` clears in a context of its own before painting. On the GPU that's an extra batch per
    frame, which is why batches are one more than groups.
  * Present at 1920x1080 still costs 1.5-1.8 ms.

### 12.2 Bin/raster profiling and the GPU clock (2026-12-13)

Asked: "yes, profile the binning and raster passes". The full write-up is in `docs/benchmark-task-6.9.md` section 13.5
(sections 12-13 there now also hold all the benchmarks of 6.12-6.16, as asked: "can you write up all these
benchmarks?").

* **At newui's pace, the GPU never leaves its low power states:** 255-480 MHz instead of 2625. The GPU work takes
  about 4x as long as in back-to-back benchmarks.
* **The rest is structure:** more groups (the separate blank clear, more than 256 draws), and fine passes over the
  whole window per group.
* Candidates are listed there. None was done.



