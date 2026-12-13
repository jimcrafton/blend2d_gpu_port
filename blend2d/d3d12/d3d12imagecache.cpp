// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12imagecache_p.h>

#include <string.h>

#if BL_TARGET_ARCH_X86 == 64
  #include <emmintrin.h>
#endif

namespace bl::D3D12Engine {

// bl::D3D12Engine - Image Cache - Hash
// ====================================

// Two hashes of the pixels: SSE2 on x86-64 (`image_hash_sse2()`, see there), otherwise a scalar one. The scalar hash
// runs two families of four 64-bit lanes over the pixels: every 8-byte word goes through one lane of each
// family. Family A is the round of XXH64; family B has the same shape with other primes and rotation. A round is a
// bijection of the word for a given lane state, and the two families mix independently, so two different images of the
// same size collide only when a lane of both families collides. The eight lanes are folded into two 64-bit halves.

static constexpr uint64_t kP1 = 0x9E3779B185EBCA87ull;
static constexpr uint64_t kP2 = 0xC2B2AE3D27D4EB4Full;
static constexpr uint64_t kP3 = 0x165667B19E3779F9ull;
static constexpr uint64_t kP4 = 0x85EBCA77C2B2AE63ull;
static constexpr uint64_t kP5 = 0x27D4EB2F165667C5ull;

static BL_INLINE uint64_t rotl64(uint64_t x, uint32_t n) noexcept { return (x << n) | (x >> (64u - n)); }

static BL_INLINE uint64_t round_a(uint64_t acc, uint64_t w) noexcept { return rotl64(acc + w * kP2, 31) * kP1; }
static BL_INLINE uint64_t round_b(uint64_t acc, uint64_t w) noexcept { return rotl64(acc + w * kP4, 27) * kP3; }

static BL_INLINE uint64_t load64(const uint8_t* p) noexcept {
  uint64_t v;
  memcpy(&v, p, sizeof(v));
  return v;
}

static BL_INLINE uint64_t avalanche_a(uint64_t h) noexcept {
  h ^= h >> 33;
  h *= kP2;
  h ^= h >> 29;
  h *= kP3;
  return h ^ (h >> 32);
}

static BL_INLINE uint64_t avalanche_b(uint64_t h) noexcept {
  h ^= h >> 33;
  h *= 0xFF51AFD7ED558CCDull;
  h ^= h >> 33;
  h *= 0xC4CEB9FE1A85EC53ull;
  return h ^ (h >> 33);
}

// bl::D3D12Engine - Image Cache - Table
// =====================================

//! Packed size of an image of `format` (A8: one byte per pixel since Task 6.15, the 32-bit formats: four). A key's
//! format may carry `BL_D3D12_IMAGE_KEY_TRACKED`.
static BL_INLINE uint64_t image_bytes(uint32_t width, uint32_t height, uint32_t format) noexcept {
  return uint64_t(width) * height * bl_d3d12_bytes_per_pixel(format & ~BL_D3D12_IMAGE_KEY_TRACKED);
}

static BL_INLINE size_t row_bytes_of(const BLD3D12ImageSource* image) noexcept {
  return size_t(image->width) * bl_d3d12_bytes_per_pixel(image->format);
}

static BL_INLINE bool key_matches(const BLD3D12ImageCacheSlot& s, const BLD3D12ImageKey& k) noexcept {
  return s.h0 == k.h0 && s.h1 == k.h1 && s.width == k.width && s.height == k.height && s.format == k.format;
}

//! First slot to probe for a key. The halves are mixed: a tracked image's key is an address and a small version.
static BL_INLINE uint32_t slot_index(const BLD3D12ImageKey& key) noexcept {
  return uint32_t(((key.h0 ^ rotl64(key.h1, 32)) * kP1) >> 40);
}

//! Index of the slot holding `key`, or of the empty slot where it would go (the table is never more than 3/4 full).
static uint32_t find_slot(const BLD3D12ImageCache* self, const BLD3D12ImageKey& key, bool* found) noexcept {
  const uint32_t mask = BL_D3D12_IMAGE_CACHE_SLOTS - 1u;
  uint32_t i = slot_index(key) & mask;
  for (;;) {
    const BLD3D12ImageCacheSlot& s = self->slots[i];
    if (s.generation != self->generation) {
      *found = false;
      return i;
    }
    if (key_matches(s, key)) {
      *found = true;
      return i;
    }
    i = (i + 1u) & mask;
  }
}

// Tracked images: open addressing by impl address, removed slots marked with 1 (rebuilt when the table fills up).
static constexpr uintptr_t kTrackedRemoved = 1u;

static BL_INLINE uint32_t tracked_index(const void* impl) noexcept {
  return uint32_t((uint64_t(uintptr_t(impl)) * kP1) >> 40) & (BL_D3D12_IMAGE_CACHE_TRACKED_SLOTS - 1u);
}

static BLD3D12TrackedImage* find_tracked(const BLD3D12ImageCache* self, const void* impl) noexcept {
  uint32_t i = tracked_index(impl);
  for (uint32_t n = 0; n < BL_D3D12_IMAGE_CACHE_TRACKED_SLOTS; n++) {
    BLD3D12TrackedImage& t = self->tracked[i];
    if (t.impl == impl)
      return &t;
    if (!t.impl)
      return nullptr;
    i = (i + 1u) & (BL_D3D12_IMAGE_CACHE_TRACKED_SLOTS - 1u);
  }
  return nullptr;
}

//! Drops the removed slots (re-inserts the live ones in place, the table is small).
static void rebuild_tracked(BLD3D12ImageCache* self) noexcept {
  BLD3D12TrackedImage live[BL_D3D12_IMAGE_CACHE_MAX_TRACKED];
  uint32_t n = 0;
  for (uint32_t i = 0; i < BL_D3D12_IMAGE_CACHE_TRACKED_SLOTS; i++) {
    const BLD3D12TrackedImage& t = self->tracked[i];
    if (t.impl && uintptr_t(t.impl) != kTrackedRemoved && n < BL_D3D12_IMAGE_CACHE_MAX_TRACKED)
      live[n++] = t;
  }
  memset(self->tracked, 0, sizeof(BLD3D12TrackedImage) * BL_D3D12_IMAGE_CACHE_TRACKED_SLOTS);
  for (uint32_t k = 0; k < n; k++) {
    uint32_t i = tracked_index(live[k].impl);
    while (self->tracked[i].impl)
      i = (i + 1u) & (BL_D3D12_IMAGE_CACHE_TRACKED_SLOTS - 1u);
    self->tracked[i] = live[k];
  }
  self->tracked_used = n;
}

//! True when the bytes of every row of `image` equal the packed copy at `copy`.
static bool pixels_equal(const BLD3D12ImageSource* image, const uint8_t* copy) noexcept {
  const size_t row_bytes = row_bytes_of(image);
  const uint8_t* row = static_cast<const uint8_t*>(image->pixels);
  for (uint32_t y = 0; y < image->height; y++, row += image->stride, copy += row_bytes) {
    if (memcmp(row, copy, row_bytes) != 0)
      return false;
  }
  return true;
}

static D3D12_RESOURCE_BARRIER transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) noexcept {
  D3D12_RESOURCE_BARRIER b {};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition.pResource = resource;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b.Transition.StateBefore = before;
  b.Transition.StateAfter = after;
  return b;
}

} // {bl::D3D12Engine}

// bl::D3D12Engine - Image Cache - Hash (Scalar)
// =============================================

// Used where SSE2 isn't guaranteed (not x86-64). Bound by the multiplier: ~9 GB/s on the development machine.
[[maybe_unused]] static void image_hash_scalar(const BLD3D12ImageSource* image, uint64_t* h0, uint64_t* h1) noexcept {
  using namespace bl::D3D12Engine;

  uint64_t a[4] = { kP1 + kP2, kP2, 0u, 0u - kP1 };
  uint64_t b[4] = { kP3 + kP4, kP4, kP5, 0u - kP3 };

  const size_t row_bytes = row_bytes_of(image);
  const uint8_t* row = static_cast<const uint8_t*>(image->pixels);

  for (uint32_t y = 0; y < image->height; y++, row += image->stride) {
    const uint8_t* p = row;
    const uint8_t* end = row + row_bytes;

    while (size_t(end - p) >= 32u) {
      const uint64_t w0 = load64(p);
      const uint64_t w1 = load64(p + 8);
      const uint64_t w2 = load64(p + 16);
      const uint64_t w3 = load64(p + 24);
      a[0] = round_a(a[0], w0); b[0] = round_b(b[0], w0);
      a[1] = round_a(a[1], w1); b[1] = round_b(b[1], w1);
      a[2] = round_a(a[2], w2); b[2] = round_b(b[2], w2);
      a[3] = round_a(a[3], w3); b[3] = round_b(b[3], w3);
      p += 32;
    }

    // The rest of the row (less than 32 bytes): 8-byte words, then the last 1-7 bytes zero extended (one 32-bit pixel,
    // or A8 pixels), into lanes 0, 1, 2, 3 in order. Every row of an image has the same length, so equal images always
    // take the same path.
    uint32_t lane = 0;
    while (size_t(end - p) >= 8u) {
      const uint64_t w = load64(p);
      a[lane] = round_a(a[lane], w);
      b[lane] = round_b(b[lane], w);
      lane++;
      p += 8;
    }
    if (p < end) {
      uint64_t v = 0;
      memcpy(&v, p, size_t(end - p));
      a[lane] = round_a(a[lane], v);
      b[lane] = round_b(b[lane], v);
    }
  }

  const uint64_t dims = (uint64_t(image->width) << 32) | image->height;

  uint64_t x = rotl64(a[0], 1) + rotl64(a[1], 7) + rotl64(a[2], 12) + rotl64(a[3], 18);
  uint64_t z = rotl64(b[0], 5) + rotl64(b[1], 17) + rotl64(b[2], 29) + rotl64(b[3], 43);
  for (uint32_t i = 0; i < 4; i++) {
    x = (x ^ round_a(0u, a[i])) * kP1 + kP4;
    z = (z ^ round_b(0u, b[i])) * kP3 + kP2;
  }

  *h0 = avalanche_a(x ^ (dims * kP5));
  *h1 = avalanche_b(z ^ (dims * kP1));
}

// bl::D3D12Engine - Image Cache - Hash (SSE2)
// ===========================================

#if BL_TARGET_ARCH_X86 == 64

namespace bl::D3D12Engine {

// The accumulation of XXH3 (long inputs) with its own secret: eight 64-bit lanes (four SSE2 registers) take 64-byte
// stripes; per lane, the data XOR a secret word gives a 32x32 -> 64-bit product of its halves, which is added together
// with the data itself (so no difference can vanish in a zero product). The secret slides by 8 bytes per stripe, and
// after 16 stripes every lane is scrambled (shift, XOR, multiply). The eight lanes are folded into two different
// 64-bit halves at the end. Each row of the image is hashed as whole stripes, its tail zero padded to one more stripe
// (the row length is fixed by the width, which is part of the key, so padding can't make two images equal).
//
// Strength: two different images of the same size collide when the 64-bit lanes they differ in end up equal (about
// 2^-64 for each lane that differs) and then the 128-bit output; that's the construction of XXH128.

static constexpr uint32_t kSecretWords = 24;
static constexpr uint32_t kStripesPerBlock = 16;
static constexpr uint32_t kPrime32 = 0x9E3779B1u;

// splitmix64, the fixed secret of the hash (192 bytes).
static constexpr uint64_t secret_word(uint32_t i) noexcept {
  uint64_t z = 0x243F6A8885A308D3ull + uint64_t(i + 1u) * 0x9E3779B97F4A7C15ull;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

struct HashSecret {
  alignas(16) uint64_t w[kSecretWords];
  constexpr HashSecret() noexcept : w {} {
    for (uint32_t i = 0; i < kSecretWords; i++)
      w[i] = secret_word(i);
  }
};

static constexpr HashSecret kSecret {};

static BL_INLINE void accumulate_stripe(__m128i acc[4], const uint8_t* p, const uint8_t* key) noexcept {
  for (uint32_t j = 0; j < 4; j++) {
    const __m128i d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + j * 16u));
    const __m128i k = _mm_xor_si128(d, _mm_loadu_si128(reinterpret_cast<const __m128i*>(key + j * 16u)));
    const __m128i product = _mm_mul_epu32(k, _mm_srli_epi64(k, 32));
    acc[j] = _mm_add_epi64(acc[j], _mm_add_epi64(product, _mm_shuffle_epi32(d, _MM_SHUFFLE(1, 0, 3, 2))));
  }
}

static BL_INLINE void scramble(__m128i acc[4]) noexcept {
  const uint8_t* key = reinterpret_cast<const uint8_t*>(kSecret.w) + sizeof(kSecret.w) - 64u;
  const __m128i prime = _mm_set1_epi32(int(kPrime32));
  for (uint32_t j = 0; j < 4; j++) {
    __m128i a = _mm_xor_si128(acc[j], _mm_srli_epi64(acc[j], 47));
    a = _mm_xor_si128(a, _mm_loadu_si128(reinterpret_cast<const __m128i*>(key + j * 16u)));
    // 64-bit lanes times a 32-bit prime: low half product plus the high half product shifted up.
    const __m128i lo = _mm_mul_epu32(a, prime);
    const __m128i hi = _mm_mul_epu32(_mm_srli_epi64(a, 32), prime);
    acc[j] = _mm_add_epi64(lo, _mm_slli_epi64(hi, 32));
  }
}

// 64 x 64 -> 128-bit product, its halves XORed (the merge of XXH3).
static BL_INLINE uint64_t mul_fold(uint64_t a, uint64_t b) noexcept {
  const uint64_t a0 = a & 0xFFFFFFFFu, a1 = a >> 32;
  const uint64_t b0 = b & 0xFFFFFFFFu, b1 = b >> 32;
  const uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
  const uint64_t mid = (p00 >> 32) + (p01 & 0xFFFFFFFFu) + (p10 & 0xFFFFFFFFu);
  const uint64_t lo = (mid << 32) | (p00 & 0xFFFFFFFFu);
  const uint64_t hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
  return lo ^ hi;
}

} // {bl::D3D12Engine}

static void image_hash_sse2(const BLD3D12ImageSource* image, uint64_t* h0, uint64_t* h1) noexcept {
  using namespace bl::D3D12Engine;

  __m128i acc[4] = {
    _mm_set_epi64x(int64_t(kP1), int64_t(kPrime32)),
    _mm_set_epi64x(int64_t(kP3), int64_t(kP2)),
    _mm_set_epi64x(int64_t(kPrime32), int64_t(kP4)),
    _mm_set_epi64x(int64_t(kP1 ^ kP5), int64_t(kP5))
  };

  const uint8_t* secret = reinterpret_cast<const uint8_t*>(kSecret.w);
  const size_t row_bytes = row_bytes_of(image);
  const size_t full_bytes = row_bytes & ~size_t(63);
  const size_t tail_bytes = row_bytes - full_bytes;
  const uint8_t* row = static_cast<const uint8_t*>(image->pixels);
  uint32_t stripe = 0;

  alignas(16) uint8_t tail[64];
  for (uint32_t y = 0; y < image->height; y++, row += image->stride) {
    for (size_t x = 0; x < full_bytes; x += 64u) {
      accumulate_stripe(acc, row + x, secret + stripe * 8u);
      if (++stripe == kStripesPerBlock) {
        scramble(acc);
        stripe = 0;
      }
    }

    if (tail_bytes) {
      memset(tail, 0, sizeof(tail));
      memcpy(tail, row + full_bytes, tail_bytes);
      accumulate_stripe(acc, tail, secret + stripe * 8u);
      if (++stripe == kStripesPerBlock) {
        scramble(acc);
        stripe = 0;
      }
    }
  }

  alignas(16) uint64_t lanes[8];
  for (uint32_t j = 0; j < 4; j++)
    _mm_store_si128(reinterpret_cast<__m128i*>(lanes + j * 2u), acc[j]);

  const uint64_t dims = (uint64_t(image->width) << 32) | image->height;
  uint64_t x = dims * kP1;
  uint64_t z = ~dims * kP2;
  for (uint32_t i = 0; i < 4; i++) {
    x += mul_fold(lanes[i * 2u] ^ kSecret.w[1 + i * 2u], lanes[i * 2u + 1u] ^ kSecret.w[2 + i * 2u]);
    z += mul_fold(lanes[i * 2u] ^ kSecret.w[13 + i * 2u], lanes[i * 2u + 1u] ^ kSecret.w[14 + i * 2u]);
  }

  *h0 = avalanche_a(x);
  *h1 = avalanche_b(z ^ rotl64(x, 29));
}

#endif // BL_TARGET_ARCH_X86 == 64

// bl::D3D12Engine - Image Cache - Hash API
// ========================================

void bl_d3d12_image_hash(const BLD3D12ImageSource* image, uint64_t* h0, uint64_t* h1) noexcept {
#if BL_TARGET_ARCH_X86 == 64
  image_hash_sse2(image, h0, h1);
#else
  image_hash_scalar(image, h0, h1);
#endif
}

// bl::D3D12Engine - Image Cache - Init & Reset
// ============================================

void BLD3D12ImageCache::reset() noexcept {
  buffer.Reset();
  if (slots)
    HeapFree(GetProcessHeap(), 0, slots);
  if (seen)
    HeapFree(GetProcessHeap(), 0, seen);
  if (tracked)
    HeapFree(GetProcessHeap(), 0, tracked);
  if (mirror)
    VirtualFree(mirror, 0, MEM_RELEASE);
  slots = nullptr;
  seen = nullptr;
  tracked = nullptr;
  mirror = nullptr;
  match = BL_D3D12_IMAGE_CACHE_MATCH_VERIFY;
  tracked_used = 0;
  last_version = 0;
  gpu_base = 0;
  byte_limit = 0;
  entry_limit = 0;
  bytes_used = 0;
  entries_used = 0;
  generation = 1;
  clear_pending = false;
  clear_fence = 0;
  readable = false;
  group_reads = false;
  copy_count = 0;
  stats = BLD3D12ImageCacheStats{};
}

BLResult bl_d3d12_image_cache_init(BLD3D12ImageCache* self, BLD3D12Device* device) noexcept {
  self->reset();

  if (!device || !device->device)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  D3D12_HEAP_PROPERTIES heap {};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;

  D3D12_RESOURCE_DESC desc {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = BL_D3D12_IMAGE_CACHE_SIZE;
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_UNKNOWN;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

  HRESULT hr = device->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&self->buffer));
  if (FAILED(hr))
    return bl_make_error(hr == E_OUTOFMEMORY ? BL_ERROR_OUT_OF_MEMORY : BL_ERROR_INVALID_STATE);

  self->slots = static_cast<BLD3D12ImageCacheSlot*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(BLD3D12ImageCacheSlot) * BL_D3D12_IMAGE_CACHE_SLOTS));
  self->seen = static_cast<BLD3D12ImageKey*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(BLD3D12ImageKey) * BL_D3D12_IMAGE_CACHE_SEEN));
  self->tracked = static_cast<BLD3D12TrackedImage*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(BLD3D12TrackedImage) * BL_D3D12_IMAGE_CACHE_TRACKED_SLOTS));
  self->mirror = static_cast<uint8_t*>(VirtualAlloc(nullptr, SIZE_T(BL_D3D12_IMAGE_CACHE_SIZE), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  if (!self->slots || !self->seen || !self->tracked || !self->mirror) {
    self->reset();
    return bl_make_error(BL_ERROR_OUT_OF_MEMORY);
  }

  self->gpu_base = self->buffer->GetGPUVirtualAddress();
  self->byte_limit = BL_D3D12_IMAGE_CACHE_SIZE;
  self->entry_limit = BL_D3D12_IMAGE_CACHE_MAX_ENTRIES;
  return BL_SUCCESS;
}

void bl_d3d12_image_cache_clear(BLD3D12ImageCache* self) noexcept {
  if (!self->slots)
    return;

  // A new generation invalidates every slot; on wrap the slots are zeroed so that no old one can match it again.
  if (++self->generation == 0u) {
    memset(self->slots, 0, sizeof(BLD3D12ImageCacheSlot) * BL_D3D12_IMAGE_CACHE_SLOTS);
    self->generation = 1;
  }
  memset(self->seen, 0, sizeof(BLD3D12ImageKey) * BL_D3D12_IMAGE_CACHE_SEEN);

  self->bytes_used = 0;
  self->entries_used = 0;
  self->clear_pending = false;
  self->clear_fence = 0;
  self->copy_count = 0;
}

void bl_d3d12_image_cache_set_limit(BLD3D12ImageCache* self, uint64_t byte_limit, uint32_t entry_limit) noexcept {
  self->byte_limit = byte_limit ? bl_min(byte_limit, BL_D3D12_IMAGE_CACHE_SIZE) : BL_D3D12_IMAGE_CACHE_SIZE;
  self->entry_limit = entry_limit ? bl_min(entry_limit, BL_D3D12_IMAGE_CACHE_MAX_ENTRIES) : BL_D3D12_IMAGE_CACHE_MAX_ENTRIES;
  bl_d3d12_image_cache_clear(self);
}

// bl::D3D12Engine - Image Cache - Lookup & Insert
// ===============================================

bool bl_d3d12_image_cache_lookup(BLD3D12ImageCache* self, const BLD3D12ImageSource* image, BLD3D12ImageKey* key, uint32_t* offset) noexcept {
  using namespace bl::D3D12Engine;

  *key = BLD3D12ImageKey{};
  if (!self->slots || !image->pixels || !image->width || !image->height)
    return false;

  // Images that could never be inserted aren't hashed at all.
  if (image_bytes(image->width, image->height, image->format) > self->byte_limit / 8u)
    return false;

  // A tracked image is keyed by the address of the sampled pixels (the area within the image) and its version.
  const BLD3D12TrackedImage* t = (image->identity && self->tracked_used) ? find_tracked(self, image->identity) : nullptr;
  if (t) {
    key->h0 = uint64_t(uintptr_t(image->pixels));
    key->h1 = t->version;
    key->format = image->format | BL_D3D12_IMAGE_KEY_TRACKED;
  }
  else {
    bl_d3d12_image_hash(image, &key->h0, &key->h1);
    key->format = image->format;
  }
  key->width = image->width;
  key->height = image->height;
  key->valid = true;

  bool found = false;
  uint32_t index = 0;
  if (!self->clear_pending)
    index = find_slot(self, *key, &found);

  // Verify: a hash hit counts only when the pixels equal the copy made when they were inserted.
  if (found && !t && self->match == BL_D3D12_IMAGE_CACHE_MATCH_VERIFY && !pixels_equal(image, self->mirror + self->slots[index].offset)) {
    self->stats.verify_failures++;
    found = false;
  }

  if (!found) {
    self->stats.misses++;
    return false;
  }

  self->stats.hits++;
  self->group_reads = true;
  *offset = self->slots[index].offset;
  return true;
}

void bl_d3d12_image_cache_insert(BLD3D12ImageCache* self, const BLD3D12ImageSource* image, const BLD3D12ImageKey* key, uint64_t upload_offset) noexcept {
  using namespace bl::D3D12Engine;

  if (!key->valid || self->clear_pending)
    return;

  // Admission: the first sighting of a hash is only remembered. Images redrawn between draws never come back. A
  // tracked image's key changes only when the application reports a change, so it's inserted at once.
  const bool is_tracked = (key->format & BL_D3D12_IMAGE_KEY_TRACKED) != 0u;
  BLD3D12ImageKey* seen = nullptr;
  if (!is_tracked) {
    seen = &self->seen[uint32_t(key->h1) & (BL_D3D12_IMAGE_CACHE_SEEN - 1u)];
    const bool seen_before = seen->valid && seen->h0 == key->h0 && seen->h1 == key->h1 &&
                             seen->width == key->width && seen->height == key->height && seen->format == key->format;
    if (!seen_before) {
      *seen = *key;
      return;
    }
  }

  if (self->copy_count >= BL_D3D12_IMAGE_CACHE_MAX_COPIES)
    return;

  const uint64_t size = image_bytes(key->width, key->height, key->format);
  const uint64_t aligned = (size + BL_D3D12_IMAGE_CACHE_ALIGNMENT - 1u) & ~uint64_t(BL_D3D12_IMAGE_CACHE_ALIGNMENT - 1u);
  if (self->bytes_used + aligned > self->byte_limit || self->entries_used >= self->entry_limit) {
    // Full: no lookups until the GPU is done with every batch that may read the cache, then it starts empty.
    self->clear_pending = true;
    self->clear_fence = 0;
    return;
  }

  bool found = false;
  const uint32_t index = find_slot(self, *key, &found);
  if (found)
    return;

  // Verify: the copy the next hash hits are compared with (packed rows, like the upload).
  if (!is_tracked && self->match == BL_D3D12_IMAGE_CACHE_MATCH_VERIFY) {
    const size_t row_bytes = row_bytes_of(image);
    const uint8_t* src = static_cast<const uint8_t*>(image->pixels);
    uint8_t* dst = self->mirror + self->bytes_used;
    for (uint32_t y = 0; y < key->height; y++, src += image->stride, dst += row_bytes)
      memcpy(dst, src, row_bytes);
  }

  BLD3D12ImageCacheSlot& slot = self->slots[index];
  slot.h0 = key->h0;
  slot.h1 = key->h1;
  slot.width = key->width;
  slot.height = key->height;
  slot.format = key->format;
  slot.offset = uint32_t(self->bytes_used);
  slot.generation = self->generation;

  BLD3D12ImageCacheCopy& copy = self->copies[self->copy_count++];
  copy.src_offset = upload_offset;
  copy.dst_offset = slot.offset;
  copy.size = uint32_t(size);
  copy.slot = index;

  self->bytes_used += aligned;
  self->entries_used++;
  self->stats.inserts++;
  if (seen)
    seen->valid = false;
}

// bl::D3D12Engine - Image Cache - Prototype Switches
// ==================================================

BLResult bl_d3d12_image_cache_set_match(BLD3D12ImageCache* self, uint32_t match) noexcept {
  if (match > BL_D3D12_IMAGE_CACHE_MATCH_VERIFY)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // The entries inserted without a copy in the mirror can't be verified: start empty.
  self->match = match;
  bl_d3d12_image_cache_clear(self);
  return BL_SUCCESS;
}

BLResult bl_d3d12_image_cache_track(BLD3D12ImageCache* self, const void* impl, bool tracked) noexcept {
  using namespace bl::D3D12Engine;

  if (!self->tracked || !impl || uintptr_t(impl) == kTrackedRemoved)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  BLD3D12TrackedImage* t = find_tracked(self, impl);
  if (!tracked) {
    // Its entries stay in the cache under versions that are never handed out again.
    if (t) {
      t->impl = reinterpret_cast<const void*>(kTrackedRemoved);
      t->version = 0;
    }
    return BL_SUCCESS;
  }

  if (!t) {
    if (self->tracked_used >= BL_D3D12_IMAGE_CACHE_MAX_TRACKED) {
      rebuild_tracked(self);
      if (self->tracked_used >= BL_D3D12_IMAGE_CACHE_MAX_TRACKED)
        return bl_make_error(BL_ERROR_OUT_OF_MEMORY);
    }
    uint32_t i = tracked_index(impl);
    while (self->tracked[i].impl && uintptr_t(self->tracked[i].impl) != kTrackedRemoved)
      i = (i + 1u) & (BL_D3D12_IMAGE_CACHE_TRACKED_SLOTS - 1u);
    if (!self->tracked[i].impl)
      self->tracked_used++;
    t = &self->tracked[i];
    t->impl = impl;
  }

  // A new version also when tracked again: an image allocated where an untracked one was never finds its entries.
  t->version = ++self->last_version;
  return BL_SUCCESS;
}

BLResult bl_d3d12_image_cache_changed(BLD3D12ImageCache* self, const void* impl) noexcept {
  using namespace bl::D3D12Engine;

  BLD3D12TrackedImage* t = (self->tracked && impl && uintptr_t(impl) != kTrackedRemoved) ? find_tracked(self, impl) : nullptr;
  if (!t)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  t->version = ++self->last_version;
  return BL_SUCCESS;
}

// bl::D3D12Engine - Image Cache - Groups & Batches
// ================================================

void bl_d3d12_image_cache_close_group(BLD3D12ImageCache* self, ID3D12GraphicsCommandList* list, ID3D12Resource* upload) noexcept {
  using namespace bl::D3D12Engine;

  ID3D12Resource* buffer = self->buffer.Get();
  if (!buffer)
    return;

  const D3D12_RESOURCE_STATES read_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  if (self->copy_count) {
    // The barrier also orders the copies after the reads of the groups recorded before.
    D3D12_RESOURCE_BARRIER to_copy = transition(buffer, self->readable ? read_state : D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list->ResourceBarrier(1, &to_copy);
    for (uint32_t i = 0; i < self->copy_count; i++) {
      const BLD3D12ImageCacheCopy& c = self->copies[i];
      list->CopyBufferRegion(buffer, c.dst_offset, upload, c.src_offset, c.size);
    }
    D3D12_RESOURCE_BARRIER to_read = transition(buffer, D3D12_RESOURCE_STATE_COPY_DEST, read_state);
    list->ResourceBarrier(1, &to_read);
    self->readable = true;
  }
  else if (self->group_reads && !self->readable) {
    D3D12_RESOURCE_BARRIER to_read = transition(buffer, D3D12_RESOURCE_STATE_COMMON, read_state);
    list->ResourceBarrier(1, &to_read);
    self->readable = true;
  }

  self->copy_count = 0;
  self->group_reads = false;
}

void bl_d3d12_image_cache_discard_group(BLD3D12ImageCache* self) noexcept {
  // The copies never run, so the slots they were going to fill must not be found. The space stays used until the
  // cache is cleared (a dropped group is rare: a failed batch).
  for (uint32_t i = 0; i < self->copy_count; i++) {
    self->slots[self->copies[i].slot].generation = 0;
    self->entries_used--;
  }
  self->copy_count = 0;
  self->group_reads = false;
}

void bl_d3d12_image_cache_begin_batch(BLD3D12ImageCache* self, uint64_t completed) noexcept {
  // Every command list starts with the buffer in COMMON: buffers decay to it when the previous list completes.
  self->readable = false;

  if (self->clear_pending && self->clear_fence != 0 && completed >= self->clear_fence) {
    bl_d3d12_image_cache_clear(self);
    self->stats.clears++;
  }
}

void bl_d3d12_image_cache_end_batch(BLD3D12ImageCache* self, uint64_t fence_value) noexcept {
  // The batch open when the cache filled up is the last one that may read it.
  if (self->clear_pending && self->clear_fence == 0)
    self->clear_fence = fence_value;
}

#endif // BL_BUILD_OPT_GPU_D3D12
