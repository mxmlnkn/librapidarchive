# Adaptive Chunk Spacing: Condensed Design

## Goal

Keep the CTU-13 speedup from adapting the compressed chunk spacing to the measured compression ratio,
but make the state and the block-finder change small enough to review.

The feature has two independent parts:

1. **Policy** in `GzipChunkFetcher`: observe decoded chunks, choose a new spacing.
2. **Bookkeeping** in `GzipBlockFinder`: remember emitted guesses so that changing the spacing does not
   invalidate prefetch cache keys or block indexes.

Only part 2 needs non-trivial state. Part 1 is a pure controller and does not belong in `Statistics`.

## Invariants

1. `m_blockOffsets` is strictly increasing and contains confirmed block starts only. Index `i` of a
   confirmed offset is its position in this vector.
2. Guesses for unconfirmed indexes form a second strictly increasing sequence. Once a guess has been
   returned by `get()`, its offset never changes, even if the spacing changes later.
3. The cache key for a confirmed offset `x` is the greatest emitted guess at or before `x`; if there is
   no such guess, it is the confirmed start containing `x`. For BGZF, which has no guesses, it is always
   the confirmed start.
4. Confirming an offset must not discard guesses greater than that offset, because workers may already
   be prefetching them.
5. `BlockMap` indexes and block-finder indexes advance together: every inserted block-finder offset is
   also pushed to `BlockMap` in `GzipChunkFetcher::appendSubchunksToIndexes()`.

## Current State After Simplification

### `PartitionGuessSchedule` (new, `src/rapidgzip/PartitionGuessSchedule.hpp`)

Owns the guess sequence and the spacing. No I/O, no mutex, no knowledge of `BlockMap`.

```cpp
class PartitionGuessSchedule
{
public:
    PartitionGuessSchedule(uint64_t initialOffsetInBits, uint64_t spacingInBits);

    void setSpacingInBits(uint64_t spacingInBits) noexcept;
    uint64_t currentSpacingInBits() const noexcept;

    // Advance the cursor behind every emitted guess <= lastConfirmedOffsetInBits.
    void confirm(uint64_t lastConfirmedOffsetInBits) noexcept;

    // Generate/return the guess for the n-th index after the last confirmed one.
    std::optional<uint64_t> get(size_t unconfirmedIndex,
                                uint64_t lastConfirmedOffsetInBits,
                                std::optional<uint64_t> fileSizeInBits);

    // Position of the emitted guess containing offsetInBits, or nothing if offsetInBits is before
    // the first unconfirmed guess.
    std::optional<size_t> findPartition(uint64_t offsetInBits,
                                        uint64_t lastConfirmedOffsetInBits) const;

    uint64_t partitionContaining(uint64_t offsetInBits) const;

    void reset(const std::vector<uint64_t>& confirmedOffsets); // imported index
    void truncateFuture() noexcept;                           // finalize

private:
    uint64_t m_currentSpacingInBits{0};
    std::vector<uint64_t> m_partitions; // first confirmed offset, then emitted guesses, append-only
    size_t m_nextPlannedIndex{0};       // first m_partitions entry > last confirmed offset
};
```

`m_partitions` replaces both former maps (`m_plannedOffsets` and `m_actualToPlanned`). It is append-only,
strictly increasing, and costs about 8 bytes per emitted guess instead of a `std::map` node plus an
`unordered_map` entry per chunk.

| Member / method | Why it exists |
| --- | --- |
| `m_currentSpacingInBits` | Spacing for guesses not emitted yet. Past guesses keep their offset. |
| `m_partitions` | Append-only history of emitted guesses, seeded with the first confirmed offset. Needed because a confirmed offset must still map to the guess that prefetched its chunk. |
| `m_nextPlannedIndex` | First partition greater than the last confirmed offset. Separates "already covered/confirmed" from "future guess" without shifting indexes. |
| `confirm()` | Recomputes the cursor after a confirmed insert. O(log N), no map rebuild. |
| `get()` | Lazily appends guesses up to the requested unconfirmed index and returns the stable offset. |
| `findPartition()` | Maps an offset in the guessed range to its position, so `GzipBlockFinder::find()` can recover a block index. |
| `partitionContaining()` | Returns the cache key for an offset: the greatest emitted guess at or before it. |
| `reset()` | Replaces guesses with imported confirmed offsets after `setBlockOffsets()`. |
| `truncateFuture()` | Drops unconfirmed guesses on `finalize()` so they cannot leak into post-EOF lookups. |

### `GzipBlockFinder`

- Holds `m_blockOffsets` (confirmed) and one `PartitionGuessSchedule m_guessSchedule`.
- `insert(uint64_t blockOffset)` has no `chunkBoundary` argument.
- `insertUnsafe()` inserts the offset, asserts sortedness, and calls
  `m_guessSchedule.confirm(m_blockOffsets.back())`.
- `get()` maps an unconfirmed block index to an unconfirmed schedule index and asks the schedule for the
  offset.
- `find()` searches confirmed offsets first, then the schedule's emitted guesses. An offset between the
  last confirmed block and the first unconfirmed guess belongs to the last confirmed block.
- `partitionOffsetContainingOffset()` returns the schedule partition, except for BGZF where it returns the
  confirmed start.
- `setBlockOffsets()` resets the schedule to the imported confirmed offsets.
- `finalize()` truncates future guesses.

### `CompressionRatioTracker` (new, `src/rapidgzip/AdaptiveChunkSchedule.hpp`)

Pure policy input. Owns the sliding window, the preemptive lower bound, and the update cadence.

```cpp
class CompressionRatioTracker
{
public:
    explicit CompressionRatioTracker(size_t windowSize);
    void record(const Sample& sample); // encoded bits, decoded bytes, stoppedPreemptively
    bool shouldUpdate() const noexcept;
    double ratio() const noexcept;
    bool sawPreemptiveStop() const noexcept;
    void onUpdate() noexcept; // clears window cadence, force flag, and preemptive lower bound
};
```

`GzipChunkFetcher` keeps only:

```cpp
bool m_adaptiveChunkSizing{false};
CompressionRatioTracker m_ratioTracker;
```

The former eight members (`m_forceChunkSizeUpdate`, `m_defaultSpacingInBits`, `m_currentSpacingInBits`,
`m_chunksSinceChunkSizeUpdate`, `m_preemptiveRatioLowerBound`, `m_recentChunkSizes`,
`m_recentEncodedSizeInBits`, `m_recentDecodedSizeInBytes`) are gone. The current spacing is read from
`GzipBlockFinder::currentSpacingInBits()`.

| Tracker member / method | Why it exists |
| --- | --- |
| sliding window (`m_recentChunks`, sums) | Smooths out single-chunk ratio outliers. |
| `m_chunksSinceUpdate` | Prevents an update on every chunk; waits one full window of fresh data. |
| `m_sawPreemptiveStop` | A decoded-size cap is direct evidence that the current spacing is too large, so it bypasses the window wait. |
| `m_preemptiveRatioLowerBound` | A capped chunk's measured ratio is only a lower bound for the true ratio of that range. |
| `record()` | Single entry point for chunk observations; also keeps the window and counters in sync. |
| `shouldUpdate()` | Encapsulates the cadence and forced-update rule. |
| `ratio()` | Returns the larger of the window ratio and the preemptive lower bound. |
| `onUpdate()` | Resets the cadence and the lower bound after an evaluation. |

`chunkScheduleUpdateCount` moved to the base `BlockFetcher::Statistics`, which is what
`ParallelGzipReader::statistics()` actually returns. The redundant
`GzipChunkFetcher::chunkScheduleUpdateCount()` and `ParallelGzipReader::chunkScheduleUpdateCount()`
accessors were removed.

## When Does the Schedule Change?

Inputs:

- `windowSize = max(8, parallelization)`.
- `maxDecoded = maxDecompressedChunkSize` (default `20 * chunkSize`).
- `targetDecoded = 0.75 * maxDecoded` (default `15 * chunkSize`).
- `ratio = max(windowRatio, preemptiveRatioLowerBound)`.
- `idealSpacing = targetDecoded / ratio`.
- `defaultSpacing = configured chunk size`.
- `minimumSpacing = min(defaultSpacing, 256 KiB)` for gzip/zlib/deflate and
  `min(defaultSpacing, 32 KiB)` for bzip2.

An update is evaluated when:

- a full window of recent chunks is available **and** at least `windowSize` chunks were processed since
  the last update; or
- the just-processed chunk stopped preemptively because it hit `maxDecoded`.

The new spacing is the largest `defaultSpacing / 2^k` that is still `<= idealSpacing`, clamped to
`minimumSpacing`. On a preemptive stop the result is additionally clamped to `min(target, current)`, so a
preemptive stop never grows the spacing.

With the default `20x` decoded cap, shrinking starts at a compression ratio above `15`, not above `20`,
because the target is 75% of the cap. The schedule is not "only for ratios > 20". It reacts earlier to
leave headroom for local ratio spikes and block-boundary overshoot. A preemptive stop at ratio > 20 makes
the update immediate. After the preemptive lower bound is consumed, the next evaluation can grow the
spacing back towards `defaultSpacing` if the measured ratio drops.

## Why `insertUnsafe(bool chunkBoundary)` Is Gone

The old flag existed only to distinguish "this boundary may consume a planned offset" from "this is an
internal subchunk boundary". With an append-only guess list, both cases are the same operation:

- insert the confirmed offset into `m_blockOffsets`;
- move the cursor behind all emitted guesses `<=` the new last confirmed offset.

The emitted guesses are never erased, so `partitionContaining()` can still return a guess that is now
inside a confirmed chunk. That is exactly the cache reuse the old `m_actualToPlanned` map provided.
No caller needs to know whether the boundary ends a chunk.

## Why Confirmed Offsets Stay in `GzipBlockFinder`

Moving confirmed offsets exclusively into `BlockMap` is attractive but not part of this change:

- BGZF populates confirmed offsets before decompression, when decoded sizes are unknown and `BlockMap`
  cannot be updated yet.
- `BlockFinder::get()`/`find()` run on worker threads; `BlockMap` has its own mutex and its own
  lock ordering. Making the finder query `BlockMap` couples the two lock domains.
- `BlockMap` also tracks EOS sentinels and decoded offsets, while the finder only needs sorted encoded
  bit offsets.

A later refactor can make `BlockMap` expose a read-only encoded-offset view and let the finder consume
it, but that is a separate change with a different risk profile.

## Bugs Fixed by the Simplification

1. Subchunk inserts used to clear all planned offsets, discarding in-flight guesses and losing the
   prefetch cache key for the following chunk. The append-only list keeps them.
2. Out-of-order confirmed inserts could collide a confirmed index with a planned index. The cursor is
   now recomputed from `m_blockOffsets.back()` after every insert.
3. `partitionOffsetContainingOffset()` could dereference `std::prev(begin)` for offsets before the first
   block. The new implementation does not.
4. `find()` and `partitionOffsetContainingOffset()` returned the next guess instead of the containing
   block for offsets between the last confirmed block and the first guess. They now return the last
   confirmed block.
5. A preemptive lower bound survived a no-op update and could pin the spacing at the floor forever. It is
   now cleared on every evaluation.
6. `finalize()` left stale future guesses visible to `find()`/`partitionOffsetContainingOffset()`.
   Future guesses are now truncated.

## Migration / Commit Order

1. **Refactor**: add `PartitionGuessSchedule` and use it for fixed spacing in `GzipBlockFinder`. No
   behavior change. Keep `insert(uint64_t)`; all tests green.
2. **Refactor**: add `CompressionRatioTracker` with unit tests, not yet wired into `GzipChunkFetcher`.
3. **Feature**: add `setSpacingInBits()` to the schedule and finder; wire the tracker into the fetcher;
   enable for every non-BGZF file type; move `chunkScheduleUpdateCount` to `Statistics`; add the
   `SHORT_TESTS`-safe dynamic-schedule test.

Each commit builds on its own. The feature commit only changes the guess policy, not the offset
bookkeeping.

## Tests

- `testGzipBlockFinder`:
  - emitted guesses stay valid cache keys after confirming offsets before, at, and after them;
  - a spacing change keeps old guesses and generates new ones from the last emitted/confirmed offset;
  - offsets before the first block and between the last confirmed block and the first guess do not
    underflow or return the next guess;
  - finalizing drops unconfirmed future guesses.
- `testGzipBlockFinder` / `CompressionRatioTracker`:
  - window fill and cadence;
  - immediate reaction to a preemptive stop;
  - preemptive lower bound is cleared after an update.
- `testParallelGzipReader::testDynamicChunkSchedule`:
  - explicitly lowers `maxDecompressedChunkSize` to `4 MiB`, so the test also works with
    `-DSHORT_TESTS` where the whole input compresses to less than one default chunk;
  - asserts `statistics().chunkScheduleUpdateCount > 0` with and without index retention.
- `testParallelBZ2Reader` / rapidgzip BZIP2 index test:
  - verifies the non-BGZF enablement does not break the BZIP2 decode path.
