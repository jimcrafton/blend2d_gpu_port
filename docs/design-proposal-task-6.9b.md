# Task 6.9b - merge the draws of a batch into shared passes (design proposal)

Status: **proposal, no code written.** Written 2026-12-12 for your review. Inputs: `docs/benchmark-task-6.9.md`
(sections 5-7), `flatten.hlsl`, `binning.hlsl`, `raster.hlsl`, `d3d12context.cpp` (`record_draw()`,
`render_device_path()`), `d3d12surface_p.h` (batches) and `d3d12transient_p.h` (rings).

## 1. Problem

After 6.9a every executed draw still costs about **14.8 µs of GPU time** (flatten 2.7, bin 6.1, raster 5.8), whatever
it draws and whatever the target size is. The cost is the chain of dependent dispatches per draw:

```
flatten : clear counter | flatten
binning : clear         | count  | scan | fill
raster  : clear         | delta  | scan | raster (+ composite)
```

with a UAV barrier between nearly every step, so the GPU drains about ten times per draw. A 1000-rect frame therefore
takes ~15 ms on the GPU against 0.1-0.2 ms on the CPU, and the newui-like window frame 6.4 ms against 1.2 ms.

The host side has the same shape: each draw makes the root signature, root parameter and dispatch calls of all ten
steps (part of the 6-9 µs recording cost per draw, section 5.2 of the benchmark).

## 2. Goal and non-goals

**Goal:** a batch of up to N draws runs a fixed number of passes (7 steps, section 4) instead of ~10 per draw. The GPU
cost becomes proportional to the work (segments, tiles, pixels) instead of the number of draws.

**Must hold:**
* **Byte-identical output** to the current per-draw path. Every float operation on a segment, every corner test,
  coverage, fill rule, alpha and composite stays exactly as it is now; only where the data lives and which dispatch runs
  it change. This gives us the strongest possible test: merged vs per-draw frames compared with tolerance 0.
* Draw order and every comp op (0..12) behave as now, including draws that overlap inside one tile.
* No heap allocation on the rendering path (fixed-size arrays in the batch slot, ring memory only).
* Overflow stays impossible by construction (host upper bounds), still checked after the fact.

**Non-goals (later items):** a glyph/image cache, a GPU stroker, async compute (5.1), host recording work beyond what
falls out naturally (6.9c), changing the flattener.

## 3. Key idea

Since 6.9a the host already knows each draw's **tile box** before recording. That makes the Vello-style "per path tile
allocation" cheap: every draw gets its own small array of *draw tiles* (its box), placed back to back in one batch
buffer at offsets the host computes with a prefix sum. All per-draw passes then become one pass over all draws:

* one flatten over the curve records of all draws (each segment remembers its draw id);
* one per-segment pass that does both the bin count and the backdrop delta into its draw's tiles;
* one scan over all draw tiles (bin offsets) and one over all draw-tile rows (backdrops);
* one bin fill;
* one **fine pass per screen tile** that walks the batch's draws **in order** and, for each draw whose box contains the
  tile, accumulates that draw's coverage and composites it into the pixel kept in a register. The target pixel is read
  once and written once per tile per batch (today: once per draw).

There is no coarse pass and no per-tile command list. With N <= 256 draws per batch the fine pass can afford to test
every draw's box (a uniform, group-wide test on a table in group-shared memory). Section 7.2 has the measured trigger
for adding a coarse pass later.

## 4. Pipeline per pass group

A *pass group* is the set of draws recorded since the last group was closed (section 6). It records these steps, a UAV
barrier between steps:

| Step | Entry | Threads / groups | Replaces (per draw today) |
| :-- | :-- | :-- | :-- |
| 1 | `group_clear` | one per draw tile (+ counters) | flatten clear, bin clear, raster clear |
| 2 | `flatten` | one per curve record of the group | flatten |
| 3 | `segment_pass` | one per segment slot (sum of the draws' bounds) | bin count, raster delta |
| 4 | `tile_scan_blocks` and `backdrop_scan` (no barrier between) | one group per 1024 draw tiles; one group per draw-tile row | bin scan, raster scan |
| 5 | `tile_scan_top` | one group | (part of bin scan) |
| 6 | `bin_fill` | one per segment slot | bin fill |
| 7 | `fine` | one 16x16 group per screen tile of the group's union box | raster |

So **7 serialized steps per group** instead of ~10 per draw. With 256 draws per group that is ~0.03 steps per draw.

### 4.1 Data (all in the existing rings, no new resources)

**Upload ring (written by the host while recording):**
* *Curve records* of each draw, as now (36 bytes, unchanged format), one block per draw.
* *Style record* of each draw: today's `Source` cbuffer contents (176 bytes, padded to 192), plus the byte offset of
  the draw's image pixels / gradient table.
* *Image pixels / gradient tables*, as now (per draw copy, section 5.3 of the benchmark showed it is not the
  bottleneck).
* *Draw table*, written once when the group is closed (64 bytes per draw):

| Field | Meaning |
| :-- | :-- |
| `record_offset`, `record_first`, `record_count` | where the draw's curve records are (byte offset in the upload ring) and their index range in the group |
| `segment_bound` | the host bound used for this draw (only for the reservation; not needed by the shaders) |
| `tile_x0, tile_y0, tiles_x, tiles_y` | the draw's tile box (6.9a) |
| `tile_base`, `row_base` | first draw tile / first draw-tile row of the draw in the group arrays |
| `clip_x0..clip_y1` | clip box in pixels |
| `fill_rule`, `comp_op`, `color`, `alpha`, `tolerance` | today's root constants |
| `style_offset` | byte offset of the style record |

The upload ring is one `ID3D12Resource`, so every offset above is relative to its base: the shaders bind the whole ring
once as a root SRV (`ByteAddressBuffer`) and read records, styles, pixels and tables at those offsets. Ring wrap is
harmless (offsets stay valid inside the resource). This removes the per-draw CBV and SRV bindings.

**Scratch ring (allocated when the group is closed, sizes are sums of host bounds):**
* segments: `float4` per slot (unchanged) + a parallel `uint` draw id per slot;
* per draw tile: count, cursor, local offset, backdrop (16 bytes);
* per 1024 draw tiles: block sum (two-level scan, below);
* bin entries (segment indexes, unchanged);
* counters: segment counter, entry total.

### 4.2 The steps in detail

1. **`group_clear`** zeroes the counters and all draw-tile arrays (counts, cursors, backdrops). One dispatch instead
   of three per draw.
2. **`flatten`**: thread *i* handles record *i* of the group. It finds its draw by a binary search over
   `record_first[]` (the draw table's first 256 entries are loaded into group-shared memory; 8 steps), loads the record
   at `record_offset + (i - record_first) * 36` and runs today's code with the draw's tolerance. The wave-aggregated
   atomic append is unchanged; it additionally stores the draw id next to each segment.
3. **`segment_pass`**: thread per segment slot (`< counter`, as now). Reads the segment and its draw id, then runs
   today's `walk(..., fill = false)` (bin count) and today's `raster_delta` loop, both with the draw's tile box instead
   of the root constants. Both only need cleared arrays, so they share one dispatch.
4. **Scans.** `tile_scan_blocks`: one group per 1024 draw tiles, exclusive scan within the block into `local offset`,
   block sum out. `backdrop_scan`: one group per draw-tile row (rows of all draws back to back; the group finds its draw
   by a binary search over `row_base`), today's chunked row scan. The two are independent and run without a barrier
   between them.
   *Why two-level:* today's `bin_scan` is a single 1024-thread group looping over chunks. That is fine for one draw
   but a group can hold ~10^5-10^6 draw tiles (256 full-screen fills at 1280x800 = 920k).
5. **`tile_scan_top`**: one group scans the block sums (<= 1024 blocks of 1024 = 1M draw tiles; the host closes the
   group earlier if more would be needed).
6. **`bin_fill`**: today's `walk(..., fill = true)`; the slot is `block_prefix[t >> 10] + local[t] + cursor++` (the
   add of the two-level scan is folded in here, so there is no extra pass).
7. **`fine`**: one group per screen tile of the union of the group's tile boxes (host-known).
   * Load the group's draw boxes into group-shared memory (`tile_x0, tile_y0, tiles_x, tiles_y` as 16-bit pairs +
     `tile_base`: 12 bytes x 256 = 3 KB).
   * `dst = g_target[xy]` once, lazily at the first draw that touches the tile.
   * For each draw `d` in order whose box contains the tile (uniform branch): draw tile
     `t = tile_base[d] + (ty - y0) * w + (tx - x0)`; skip when its count is 0 and its backdrop is 0; otherwise run
     today's segment loop (chunks of 256 pieces into group-shared memory, `build_piece`, `clamp_mean`), today's fill
     rule, coverage quantization, clip test, alpha, `fetch_source()` (reading the draw's style record) and
     `bl_composite_masked(op, src, dst, mask, xrgb)`; `dst` stays in a register, still packed to 8 bits per channel
     after every draw exactly as today.
   * Write `g_target[xy] = dst` once if any draw changed the pixel.

**Why the output is byte-identical:** every operation on a segment uses the same absolute coordinates, the same box
(the draw's own 6.9a box) and the same order of float operations. The winding accumulation is a sum in the order of
the tile's entry list, which is arbitrary today too (atomic arrival order), so there is no new nondeterminism. The
composite chain per pixel is the same sequence of 8-bit results as today's per-draw read-modify-write. The only
difference is the register instead of a texture round trip between draws.

### 4.3 Host side per draw

Recording a draw no longer touches the command list. It:
1. converts the path to curve records in the upload ring (unchanged);
2. computes the segment bound, bbox and tile box (unchanged);
3. resolves the style into a style record (+ image / LUT upload, unchanged);
4. appends a draw-table entry to a fixed array in the batch slot (`BLD3D12BatchSlot::draws[256]` already exists for the
   counter checks; it is replaced by this table) and adds to the group's running sums (records, segment bound, draw
   tiles, rows, entry bound, union box).

When the group is closed the host allocates the scratch blocks with those sums, uploads the draw table and records the
7 steps. That moves all D3D12 calls from per draw to per group, which should also reduce the 6-9 µs host cost per draw
(estimate only; measured in step 6.9b-2).

## 5. Overflow and memory

* Capacities are the sums of today's per-draw upper bounds (Wang's formula + 1 per curve; `bin_entry_capacity()` per
  box), so an overflow still cannot happen unless a bound is wrong. The check moves from per draw to per group: the
  batch slot keeps one counter/total pair per group and `retire_batch()` reports `BL_ERROR_OUT_OF_MEMORY` through the
  next `flush()` exactly as today.
* Per-group caps (host closes the group before a draw would exceed them): 256 draws (unchanged), 1M draw tiles (scan
  limit), segment and entry sums under `BL_D3D12_CONTEXT_MAX_SEGMENTS` / `MAX_BIN_ENTRIES`, and the scratch ring.
* Scratch per small draw: today 2.3 KB; merged about the same (16 B per draw tile instead of the same fields spread over
  four allocations, + 4 B draw id per segment).
* Ring exhaustion while recording a draw: the open group is closed and submitted, then the draw is recorded again
  (today's retry, moved from "per draw" to "per group").

## 6. Group boundaries

A group is closed (its 7 steps recorded) when:
* the batch is submitted (`flush()`, batch full, end of the context);
* a per-group cap would be exceeded (section 5);
* `bl_d3d12_surface_upload_rect()` writes the target: the open group is closed first so the upload lands between the
  draws before and after it (one command list can hold several groups);
* ring memory runs out (retry as above).

No state change closes a group: comp op, fill rule, style, clip, alpha and transform are all per draw in the table.

## 7. Expected effect and what could go wrong

### 7.1 Estimate (to be measured, not promised)

* Fixed GPU cost per group: 7 steps; at today's ~1.5 µs per dependent step that is ~10-20 µs per group of up to 256
  draws, i.e. **< 0.1 µs per draw** instead of ~14.8.
* What remains is real work: flatten and segment work (small), and the fine pass over the union box, which tests 256
  boxes per tile. For a full 1280x800 union (4000 tiles x 256 draws) that is ~1M uniform box tests per group; I
  expect tens of µs, not ms.
* 1000 small rects: GPU from ~15 ms to (estimate) 0.3-1 ms. The frame then becomes **host bound** (~6 ms of recording
  today, maybe ~3-5 ms after the D3D12 calls move out of the draw); that is what 6.9c then has to attack. So 6.9b alone
  will most likely not reach CPU parity on UI frames, but it removes the GPU floor that makes parity impossible.
* Large paths (few draws, many pixels): roughly unchanged, maybe a little faster (one target read/write per tile).

### 7.2 Risks

| Risk | Mitigation |
| :-- | :-- |
| Fine pass box loop grows with draws x tiles (e.g. 256 small draws spread over a 4K target) | Measure `fine` per group in the bench. If it dominates, add a coarse pass (per screen tile, a bitmask / list of the draws whose box contains it) - a known Vello step, deliberately left out of the first version. |
| One tile covered by many heavy draws makes one fine group run long | Same total work as today, just in one dispatch; frame times are ms, TDR limit is 2 s. |
| Wrong draw lookup (binary search, tile bases) mixes draws | Byte-identical comparison with the per-draw path over many scenes catches any mix-up; mutation check (section 8). |
| Bigger blast radius of an (impossible) overflow: a whole group instead of one draw | Same reporting as today; bounds are unchanged and were never exceeded in any test or bench run. |
| Group-shared memory (3 KB table + today's 8 KB pieces) | Well under 32 KB. |
| Unit tests of the per-draw APIs (`d3d12_flatten`, `d3d12_binning`, `d3d12_raster`) | Kept while the per-draw path exists (section 9, question 1). |

## 8. Verification

* **Byte identity:** new unit case `d3d12_context` "Merged draws": each scene drawn with the merged path and with the
  per-draw path, compared with tolerance 0. Scenes: all comp ops overlapping in one tile, both fill rules, solid /
  pattern / all gradients / blits, clips and global alpha changing between draws, text, strokes, draws outside the clip
  (skipped), 1000 draws (4 batches), a full batch boundary inside an overlap, `upload_rect` between draws, XRGB32 target,
  an out-of-memory retry.
* **Existing suites unchanged:** `bl_test_runner`, `bl_test_context_d3d12` (18/0/0, plus stroke/text commands with seeds
  1, 7, 42, 1234), `bl_test_d3d12_device`, `bl_test_context_simple` / `jit` (324) / `mt`.
* **Mutation checks:** reversing the draw order in `fine`, and an off-by-one in `tile_base`, must both make the new case
  fail.
* **Bench:** `bl_bench_d3d12 --frames=60 --warmup=10 --csv=...` three runs, results added as section 8 of
  `docs/benchmark-task-6.9.md` (per-step timestamps per group instead of per draw; GPU µs per draw = group time / draws).
  Also measure 256 vs 512 vs 1024 draws per batch (the fine-pass table then needs 6-12 KB).

## 9. Questions for you

1. **Keep the per-draw path during 6.9b?** I recommend keeping it behind an internal switch (on the private profiling
   interface in `d3d12profile_p.h`) until the merged path is confirmed, because it is the reference for the byte
   identity tests and the bench A/B, and then removing it in a cleanup step (porting the per-pass unit tests to the new
   entry points).
2. **Split into steps?** Proposed:
   * **6.9b-1:** merged pipeline (new shader entries, draw table, group close, profiling per group), byte-identity
     tests, all suites. Stop for your confirmation.
   * **6.9b-2:** benchmark (three runs, batch size 256/512/1024), write-up, decision on the coarse pass and on removing
     the per-draw path. Stop.
3. **Shader files:** I would move the shared functions of `raster.hlsl` / `binning.hlsl` (walk, orient, build_piece,
   clamp_mean, fetch_source, the gradient code) into an include (`rastercommon.hlsl`) so the per-draw and merged entry
   points use literally the same code, and put the merged entries in a new `merged.hlsl` (registered with
   `blend2d_add_hlsl_shader` in `CMakeLists.txt`). Alternative: add the entries to the existing files. The include
   keeps byte identity easy to argue.
4. **Profiling interface:** per-draw pass timestamps (4 per draw) become per-group step timestamps (8 per group). The
   interface is private (`_p.h`), but `bl_bench_d3d12` prints per-pass columns; those change to per-step columns. OK?

## 10. Alternatives considered

* **Full Vello pipeline** (path tags, coarse rasterizer, per-tile command lists, indirect dispatch): scales to
  thousands of draws per batch, but adds 4-6 more passes and much more code. Not needed at 256 draws; the coarse pass is
  the one piece to add if section 7.2 says so.
* **Indirect dispatch sized by GPU counters only:** cuts wasted threads, but not the barriers; the floor stays.
* **Rasterize small draws on the CPU into an atlas** (Skia Graphite's approach): would hide the floor for tiny paths
  but makes the backend hybrid and adds an upload per draw; against the goal of a pure GPU backend. Kept as a fallback
  idea if 6.9b + 6.9c do not get UI frames close enough.
* **Async compute / more queues (5.1):** overlaps independent work, but each draw's chain stays serial.

Sources for the Vello / Skia points: the web research summarized in `plan.md` (Task 6.9, 2026-11-01):
github.com/linebender/vello `doc/roadmap_2023.md`; skia.googlesource.com `src/gpu/graphite/RendererProvider.h`,
`ComputePathAtlas.cpp`, `compute/VelloComputeSteps.h`. The draw-tile allocation from known boxes and the "fine pass
loops over the batch's draws" scheme are this design's own simplifications for small batches.
