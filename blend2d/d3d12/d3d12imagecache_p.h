// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12IMAGECACHE_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12IMAGECACHE_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12device_p.h>
#include <blend2d/d3d12/d3d12raster_p.h>

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

// Image cache (Task 6.11, design: docs/design-proposal-image-cache.md, option B).
//
// The pixels an image draw samples (a blit or a pattern style) are copied into the upload ring and read by the fine
// pass from there, over PCIe on a discrete GPU. The cache keeps copies in a buffer in video memory instead, keyed by a
// 128-bit hash of the sampled pixels with their size and format, confirmed by comparing the pixels with a copy (see
// "Matching" below): a Blend2D image has no change counter, so only the content can tell that it's the same image. A draw whose pixels are found reads them from the cache (no copy, no
// upload); a miss uploads as before and, when the same hash was seen before (an image drawn twice), copies the upload
// into the cache on the GPU for the next draws. Images redrawn between draws never repeat a hash and stay out.
//
// The copies of a group of merged draws are recorded when the group is closed, before its passes, so every draw of the
// group (also the one that inserted the image) finds the pixels in place. When the cache is full, lookups stop and the
// cache is cleared once the GPU completed the batch that was open at that time (no draw in flight can read it then).

//! Video memory of the cache (fixed, created with the surface).
static constexpr uint64_t BL_D3D12_IMAGE_CACHE_SIZE = 64u * 1024u * 1024u;
//! Slots of the hash table (a power of two) and the entries it holds at most (3/4 of the slots).
static constexpr uint32_t BL_D3D12_IMAGE_CACHE_SLOTS = 4096u;
static constexpr uint32_t BL_D3D12_IMAGE_CACHE_MAX_ENTRIES = 3072u;
//! Slots of the table of hashes seen once (direct mapped, a power of two).
static constexpr uint32_t BL_D3D12_IMAGE_CACHE_SEEN = 4096u;
//! Copies recorded with one group at most: one per draw.
static constexpr uint32_t BL_D3D12_IMAGE_CACHE_MAX_COPIES = 256u;
//! Alignment of an image in the cache.
static constexpr uint32_t BL_D3D12_IMAGE_CACHE_ALIGNMENT = 256u;
//! Slots of the table of tracked images (a power of two) and the images it holds at most (3/4 of the slots).
static constexpr uint32_t BL_D3D12_IMAGE_CACHE_TRACKED_SLOTS = 1024u;
static constexpr uint32_t BL_D3D12_IMAGE_CACHE_MAX_TRACKED = 768u;
//! Set in `BLD3D12ImageKey::format` of a tracked image's key (pixel address + version, no hash): such a key never
//! equals a content key.
static constexpr uint32_t BL_D3D12_IMAGE_KEY_TRACKED = 0x80000000u;

// Matching (chosen after comparing prototypes, docs/design-proposal-image-cache.md section 8):
//
//   * Verify (`BL_D3D12_IMAGE_CACHE_MATCH_VERIFY`, the default): the cache keeps a copy of every inserted image in
//     system memory (`mirror`, same offsets as the video memory buffer); a hash hit is only taken when the sampled
//     pixels equal the copy, so a hash collision can't draw a wrong image (it counts as a miss and in
//     `verify_failures`). The hash only finds the candidate. `BL_D3D12_IMAGE_CACHE_MATCH_HASH` (the hash alone) stays
//     selectable through the debug interface for measurements.
//   * Tracked images (`BLD3D12Surface::track_image()`, opt-in): the application promises to report every change of the
//     image with `image_changed()` (like `cairo_surface_mark_dirty()` or Skia's `notifyPixelsChanged()`). Its draws are
//     keyed by the address of the sampled pixels and the image's version (a number never reused by the cache), neither
//     hashed nor compared, and inserted on their first draw.

//! How a hash hit is matched (see above).
enum BLD3D12ImageCacheMatch : uint32_t {
  //! The 128-bit hash with the size and format is the equality test (measured alternative).
  BL_D3D12_IMAGE_CACHE_MATCH_HASH = 0,
  //! The hash finds a candidate; the pixels are compared with the copy in system memory (default).
  BL_D3D12_IMAGE_CACHE_MATCH_VERIFY = 1
};

//! 128-bit content hash with the size and format of the image it was computed from. A tracked image's key holds the
//! address of the sampled pixels and its version instead, with `BL_D3D12_IMAGE_KEY_TRACKED` set in `format`.
struct BLD3D12ImageKey {
  uint64_t h0, h1;
  uint32_t width, height, format;
  //! False when the image can't be cached (larger than 1/8 of the cache): no hash was computed.
  bool valid;
};

//! An image the application reports changes of. `impl` is the image's `BLImageImpl` (nullptr = empty slot, 1 = removed).
struct BLD3D12TrackedImage {
  const void* impl;
  uint64_t version;
};

struct BLD3D12ImageCacheSlot {
  uint64_t h0, h1;
  uint32_t width, height, format;
  //! Byte offset of the pixels in the cache buffer.
  uint32_t offset;
  //! Valid while equal to the cache's generation.
  uint32_t generation;
};

struct BLD3D12ImageCacheCopy {
  uint64_t src_offset;
  uint32_t dst_offset;
  uint32_t size;
  uint32_t slot;
};

struct BLD3D12ImageCacheStats {
  uint64_t hits;
  uint64_t misses;
  uint64_t inserts;
  uint64_t clears;
  //! Verify: hash hits whose pixels differed from the copy (a collision, or a test that changed the copy).
  uint64_t verify_failures;
};

struct BLD3D12ImageCache {
  Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
  uint64_t gpu_base = 0;
  //! Bytes and entries the cache may use (the whole buffer and `MAX_ENTRIES` unless lowered by the tests).
  uint64_t byte_limit = 0;
  uint32_t entry_limit = 0;
  uint64_t bytes_used = 0;
  uint32_t entries_used = 0;
  uint32_t generation = 1;

  //! Full: no lookups until the cache is cleared, which happens when the GPU completed `clear_fence` (0 = the batch
  //! that was open when the cache filled up isn't submitted yet).
  bool clear_pending = false;
  uint64_t clear_fence = 0;

  //! The buffer is in NON_PIXEL_SHADER_RESOURCE (else COMMON, where every batch starts: buffers decay to it).
  bool readable = false;
  //! A draw of the open group reads from the cache.
  bool group_reads = false;
  uint32_t copy_count = 0;

  //! `BLD3D12ImageCacheMatch`.
  uint32_t match = BL_D3D12_IMAGE_CACHE_MATCH_VERIFY;
  //! Tracked images: count (removed slots included until the table is rebuilt) and the last version handed out.
  uint32_t tracked_used = 0;
  uint64_t last_version = 0;

  BLD3D12ImageCacheStats stats {};
  BLD3D12ImageCacheSlot* slots = nullptr;
  BLD3D12ImageKey* seen = nullptr;
  //! Verify: copy of the cache buffer in system memory (reserved and committed with the cache; the OS backs the pages
  //! only once they are written).
  uint8_t* mirror = nullptr;
  BLD3D12TrackedImage* tracked = nullptr;
  BLD3D12ImageCacheCopy copies[BL_D3D12_IMAGE_CACHE_MAX_COPIES] {};

  BLD3D12ImageCache() noexcept = default;
  BL_NONCOPYABLE(BLD3D12ImageCache)
  ~BLD3D12ImageCache() noexcept { reset(); }

  void reset() noexcept;
};

//! Creates the cache buffer (video memory) and its tables. Called once with the surface.
BL_HIDDEN BLResult bl_d3d12_image_cache_init(BLD3D12ImageCache* self, BLD3D12Device* device) noexcept;

//! Forgets every image now. Only when no batch in flight or recorded reads the cache (the surface is drained).
BL_HIDDEN void bl_d3d12_image_cache_clear(BLD3D12ImageCache* self) noexcept;

//! Limits the bytes and entries the cache uses (tests; 0 = the full cache) and clears it. Same condition as `clear()`.
BL_HIDDEN void bl_d3d12_image_cache_set_limit(BLD3D12ImageCache* self, uint64_t byte_limit, uint32_t entry_limit) noexcept;

//! Computes the key of `image` and looks it up. Returns true and the byte offset of its pixels in the cache buffer on a
//! hit (the open group then reads the cache); otherwise `key` is what `insert()` needs after the pixels were uploaded.
BL_HIDDEN bool bl_d3d12_image_cache_lookup(BLD3D12ImageCache* self, const BLD3D12ImageSource* image, BLD3D12ImageKey* key, uint32_t* offset) noexcept;

//! After a miss: the pixels of `key` (those of `image`) were uploaded at `upload_offset` of the upload ring. Inserts
//! them (a copy recorded when the open group is closed) when the hash was seen before (a tracked image: always) and
//! there is room.
BL_HIDDEN void bl_d3d12_image_cache_insert(BLD3D12ImageCache* self, const BLD3D12ImageSource* image, const BLD3D12ImageKey* key, uint64_t upload_offset) noexcept;

//! Selects how hash hits are matched (`BLD3D12ImageCacheMatch`) and clears the cache. Same condition as `clear()`.
BL_HIDDEN BLResult bl_d3d12_image_cache_set_match(BLD3D12ImageCache* self, uint32_t match) noexcept;

//! Starts (`tracked` true) or stops tracking the image whose impl is `impl`. Starting again gives it a new version.
BL_HIDDEN BLResult bl_d3d12_image_cache_track(BLD3D12ImageCache* self, const void* impl, bool tracked) noexcept;

//! A tracked image changed: its next draws get a new version (and so a new key). `BL_ERROR_INVALID_VALUE` when `impl`
//! isn't tracked.
BL_HIDDEN BLResult bl_d3d12_image_cache_changed(BLD3D12ImageCache* self, const void* impl) noexcept;

//! Called when a group is closed, before its passes: records the group's copies from `upload` and the barriers that
//! make the buffer readable by the passes.
BL_HIDDEN void bl_d3d12_image_cache_close_group(BLD3D12ImageCache* self, ID3D12GraphicsCommandList* list, ID3D12Resource* upload) noexcept;

//! Called when an open group is dropped without being recorded: its inserts are forgotten (their copies never run).
BL_HIDDEN void bl_d3d12_image_cache_discard_group(BLD3D12ImageCache* self) noexcept;

//! Called when a batch is opened (`completed` = the GPU's completed fence value): clears a full cache when the GPU is
//! done with every batch that could read it.
BL_HIDDEN void bl_d3d12_image_cache_begin_batch(BLD3D12ImageCache* self, uint64_t completed) noexcept;

//! Called when a batch was submitted with `fence_value`.
BL_HIDDEN void bl_d3d12_image_cache_end_batch(BLD3D12ImageCache* self, uint64_t fence_value) noexcept;

//! 128-bit hash of the pixels of `image` (exposed for the tests).
BL_HIDDEN void bl_d3d12_image_hash(const BLD3D12ImageSource* image, uint64_t* h0, uint64_t* h1) noexcept;

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12IMAGECACHE_P_H_INCLUDED
