// Tile walk of the binning (Task 3.2), used by the `segment_pass` (count) and `bin_fill` steps of merged.hlsl, so both
// visit exactly the same tiles. Written for the per-draw binning.hlsl, moved here unchanged in Task 6.9b (the grid box
// is a parameter instead of root constants) and kept when binning.hlsl was removed (Task 6.9b-3).
//
// Overflow: counts and the total keep counting, entries past the capacity are not stored; the host maps total >
// capacity to an out of memory error.
//
// The includer defines, before including this file:
//   void bin_visit(uint segment_index, uint tile_base, uint local_tile, bool fill)
// which is called for every tile the segment touches; `local_tile = (ty - tile_y0) * tiles_x + (tx - tile_x0)`.
//
// Rules of the walk (count and fill always visit the same tiles):
//   - Rows are the 16 pixel bands the segment touches. Tiles are CLOSED boxes: a segment that ends exactly on a band
//     border is listed in the next band too (Task 3.3: the fine pass needs the tile that a segment enters or touches
//     exactly at its top-left corner, see docs/design-notes-task-3.3.md).
//   - Inside a band the x range of the segment clipped to that band is covered: [floor(xmin / 16), floor(xmax / 16)],
//     so a segment that ends exactly on a column border is listed in the next column too.
//   - Parts above the top and below the bottom of the grid are dropped. Parts to the right of the grid are dropped
//     (they cannot influence pixels to their left). Parts to the left of the grid are CLAMPED to its first column so the
//     rasterizer still sees their winding contribution.
//   - Float error can list a tile that the segment only touches within a tiny epsilon, and can miss a tile that the
//     segment only grazes within the same epsilon.

#ifndef BLEND2D_D3D12_BINCOMMON_HLSL
#define BLEND2D_D3D12_BINCOMMON_HLSL

static const float kBinTileSize = 16.0;

// Visits all tiles of the grid box [tile_x0, tile_x0 + tiles_x) x [tile_y0, tile_y0 + tiles_y) (target tiles) that
// `seg` touches. Coordinates are absolute target pixels, so every float operation is the same for every box.
void bin_walk(float4 seg, uint segment_index, bool fill, uint tile_base, uint tile_x0, uint tile_y0, uint tiles_x, uint tiles_y)
{
  precise float2 a = seg.xy;
  precise float2 b = seg.zw;
  if (a.y > b.y) {
    float2 t = a;
    a = b;
    b = t;
  }

  // Grid bounds in target pixels (multiples of 16, exact in float).
  int col0 = int(tile_x0);
  int col1 = int(tile_x0 + tiles_x) - 1;
  int row0 = int(tile_y0);
  int row1 = int(tile_y0 + tiles_y) - 1;
  precise float grid_y0 = float(row0) * kBinTileSize;
  precise float grid_x1 = float(col1 + 1) * kBinTileSize;
  precise float grid_y1 = float(row1 + 1) * kBinTileSize;

  // Entirely above, below or right of the grid (non-finite data fails every comparison and is dropped as well).
  if (!(b.y >= grid_y0) || !(a.y < grid_y1) || !(min(a.x, b.x) < grid_x1))
    return;

  precise float seg_xmin = min(a.x, b.x);
  precise float seg_xmax = max(a.x, b.x);
  precise float dy = b.y - a.y;
  precise float dx = b.x - a.x;

  int ty0 = int(floor(max(a.y, grid_y0) / kBinTileSize));
  int ty1 = int(floor(min(b.y, grid_y1) / kBinTileSize));
  ty0 = min(ty0, row1);
  ty1 = clamp(max(ty1, ty0), row0, row1);

  for (int ty = ty0; ty <= ty1; ty++) {
    precise float lo = max(a.y, float(ty) * kBinTileSize);
    precise float hi = min(b.y, float(ty + 1) * kBinTileSize);
    hi = max(hi, lo);

    precise float xa = a.x;
    precise float xb = b.x;
    if (dy > 0.0) {
      xa = a.x + (lo - a.y) * dx / dy;
      xb = a.x + (hi - a.y) * dx / dy;
    }

    precise float xmin = clamp(min(xa, xb), seg_xmin, seg_xmax);
    precise float xmax = clamp(max(xa, xb), seg_xmin, seg_xmax);
    if (!(xmin < grid_x1))
      continue;

    // Parts left of the grid are clamped to its first column (their winding still matters).
    int tx0 = clamp(int(floor(xmin / kBinTileSize)), col0, col1);
    int tx1 = clamp(int(floor(xmax / kBinTileSize)), col0, col1);
    tx1 = max(tx1, tx0);

    for (int tx = tx0; tx <= tx1; tx++)
      bin_visit(segment_index, tile_base, uint(ty - row0) * tiles_x + uint(tx - col0), fill);
  }
}

#endif // BLEND2D_D3D12_BINCOMMON_HLSL
