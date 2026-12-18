# Version 2.1.0 built on 2026-12-18

## Features

 - Add `--io-read-method` to `ibzip2`. (d71a26df3, 7479b983d)
 - Harden the Linux CLI with process hardening, a seccomp syscall denylist, and Landlock filesystem confinement.
   Add `--no-sandbox` for debugging. (9a7aa431d, 8a5f93ad3, cd7fa891d, 95ca2ad14, 00f9afd86)
 - Report per-thread busy time and fill factor in block-fetcher verbose profiles. (f2831ccf1)
 - Accept generic `os.PathLike` objects for file paths in the Python wrappers. (9ce65af40)

## Performance

 - Replace block-fetcher future polling with `ThreadPool::waitForAnyCompletion`. (be306d889)
 - Spawn enough thread-pool workers for queued tasks to avoid serializing decoding. (24289f103)
 - Forward automatic finder parallelism in `ibzip2` without an 8-thread cap. (74680901c)
 - Cap physical-core counting by the affinity mask. (2f4206a3c)

## Fixes

 - Improve support on 32-bit systems and for large files. (75a379d2b, 987c2973f, 7ed99d000, 232119b56, 24a45609c)
 - Use Unicode paths and 64-bit file APIs on native Windows. (1c80d94d4, 7fd7a3919)
 - Improve support on big-endian hosts. (9fa9f7214, 1046ace06)
 - Handle short reads in `BitStringFinder` and drain submitted scans before stopping the pool. (4231902b5, 46e4d8c60)
 - Validate bzip2 indexes and accept legacy indexes ending with the EOS block. (b10fcc0ca, 37bdb592c, dbb423278)
 - Fix bzip2 compression edge cases: bound compression sizes and fix the stream-boundary `BZh` check.
   (f830ef97b, 42e0bca8f)
 - Truncate partial output on failure and preserve existing files on MSVC. (160feae8f, b5ad59d55, abded6d27)
 - Refuse output paths referring to the input or each other, and test file existence instead of just readability.
   (fcc5f31c9, a5db6d57e, c008c16fc, a8cfbfd99)
 - Deduce default output paths for all supported formats, not only `.gz`, and fall back to `<input>.out` when the
   input name is exactly the compression suffix (for example `.gz`). (fa04f0722, cd49ea023)
 - Keep informational output off structured index and offset data written to stdout. (43087cae1)
 - Harden against overflows in ranges, file offsets, buffer sizes, and relative seeks.
   (3f4dc143c, d0ac99faa, ad4f8a3a4, 35a4f429a, b2064c67f)
 - Improve Python CLI argv and path forwarding: encode paths and arguments with the filesystem encoding, reject
   embedded NUL bytes, and keep CLI argv alive. (2d3aff9bf, 78b9c7a6e, 9dac24555, 32a2d6669, a029e8d3d)
 - Initialize parallel bzip2 readers before validation. (9753d99cc)
 - Propagate exceptions from block-finder, SinglePass, and FileReader worker threads instead of terminating or
   treating read errors as EOF. (f377dcfb8, cf96129b5, 82032ec7d)
 - Release the GIL while joining block-finder and SinglePass reader threads to avoid deadlocks.
   (c2aa162f0, 71ac63ed1)
 - Discard queued thread-pool tasks on stop. (4fdf11b2d)
 - Fix cache LRU eviction bookkeeping and reset the eviction strategy in `clear()`. (29559bb24, 76d9f6a2b)
 - Fix `SinglePassFileReader` EOF, close, after-close, and lost wakeup behavior. (f5f49f750, b0e5b224c)
 - Fix `BitReader` null-buffer skips and end-relative seeks for unknown-size streams. (bb861cdbb)
 - Harden `SharedFileReader` lifetime and transfer on early exits. (d61bf8f4f)
 - Fix `StreamAdapter` position validation and empty-get-area offsets. (56df63ef6, 688d207b8)
 - Close descriptors when `fdopen` fails. (942e5d89c)
 - Fix range parsing when an infinite range follows a line-based range in `--ranges`. (d17948ac8)
 - Read block-fetcher statistics under the analytics mutex. (4de98174a)
 - Handle zero and undefined uncertainty when formatting statistics. (26bab1e29)
 - Reject zero decompressed-size mismatch in `SimpleRunLengthEncoding`. (7727281b2)

## Build

 - Allow Python builds to link system libsais and bzip2. (bf2dd4f12)
 - Relax setuptools requirements and import `CompileError` from `setuptools.errors` with a distutils fallback.
   (169d4ed18, ff56d6244)
 - Fix macOS builds by undefining the SDK `BYTE_SIZE` macro. (7fa22632e)


# Version 2.0.1 built on 2026-11-19

## Fixes

 - Restore the x86 SIMD bzip2 symbol decoder dispatch. The support predicate used an undefined build macro,
   so every x86 build silently ran the portable decoder. On the verification host, 64 MiB base64 decoding
   improved from 106.8 to 135.2 MB/s median, with the best run from 110.5 to 139.5 MB/s.
 - Restore the x86 SIMD bit string finder dispatch. The bzip2 block finder also used an undefined guard and
   fell back to the generic `string_view` scan. Bzip2 block finding improved from 85.2 to 57.1 ms on the same
   corpus, and the bit string finder from 1.75 to 3.37 GB/s.

## Build

 - Hide internal symbols in the Python extensions.
 - Prefix the vendored bzip2 and libsais symbols so librapidarchive can be linked alongside other copies
   in the same binary.


# Version 2.0.0 built on 2026-11-18

This major release introduces some small Python wrapper API breaks,
comes with major 2-8x performance improvements over 1.7.0 depending on dataset and thread count,
and is the first release using AI assistance.

## Features

 - Add parallel bzip2 compression to the `ibzip2` CLI.
 - Add `--count`, `--count-lines`, byte `--ranges`, and `--import-index`/`--export-index` to the `ibzip2` CLI.
 - Stream the bzip2 block offset index through `-L`/`--export-index` while decoding and compressing.
   `--list-offsets` remains an alias for compatibility. The compression-side scan works from the in-memory chunk,
   so it also supports writing compressed data to stdout. Empty streams get an EOS-plus-sentinel index,
   and chunks whose inner block offsets cannot be derived are rejected instead of writing an incomplete index.
 - Add `import_index` and `export_index` to `IndexedBzip2File` for the plain text bzip2 block offset index.

## Performance

 - Reuse the bzip2 block decoder state and `BlockData` buffers across blocks
   (1.01x single-core, 1.03x text64 at P4).
 - Decode run records and invert the BWT with interleaved chains instead of libsais
   (1.32x Silesia single-core, Huffman 0.74 s -> 0.64 s, and inverse BWT 0.64 s -> 0.41 s).
 - Replace the eight-pass byte-shifted `std::string_view::find` block-magic search with a single
   word/SIMD scan and runtime dispatch to portable, SSE2, AVX2, or AVX-512 kernels (about 2x finder
   bandwidth on cache-resident data and 1.5x on 64 MiB).
 - Add SSE4.1, AVX2, and AVX-512 symbol decoding kernels, selected per block from the Huffman code
   lengths (1.23x Silesia and 1.26x text64 single-core).
 - Dispatch the last-to-first mapping builder to AVX2 or AVX-512 at runtime so prebuilt wheels use the
   wider stores on capable x86 CPUs.
 - Pack the Huffman LUT entry and MTF list (1.07x text decode).
 - Make the MTF update branchless (1.28x base64 decode).
 - Compute the bzip2 CRC with slicing-by-N tables, and with PCLMUL/VPCLMULQDQ where available
   (4.2x on constant data, 2.9-3.0x on RLE boundary data, 1.9x on high-ratio files).
 - Allocate parallel bzip2 blocks at their exact decoded size and prefetch the last block
   (3.1x on constant data and 4.0x on RLE boundary data with eight physical cores).
 - Decode the next Huffman symbol ahead of the MTF update (1.05-1.10x on text, DNA, and random data).
 - Use NEON for the bzip2 MTF and RLE expansion, symbol kernel, and last-to-first mapping builder on ARM.
 - Decode the sequential reader in 64 KiB chunks, emit RLE1 runs incrementally, store short runs with
   one word write, and add a 64-byte AVX-512 RLE scan.
 - Keep the block decoder state off the worker stack, avoid zero-initializing and reuse the per-block
   BWT buffers, and parse the next block header in the worker.
 - Avoid `RawIOBase.readall`'s 8 KiB chunks and reallocations in the Python wrapper.
 - Fix a performance regression when repeatedly reading less than the chunk size per call.
 - Use the physical core count for automatic `ibzip2` parallelization because it scales not well beyond.

## Fixes

 - Return `None` from `IndexedBzip2File.size()` when the uncompressed size is
   not known yet instead of returning 0.
 - Make `ibzip2 --test` work without also passing `--decompress`.
 - Honor the requested block-finder parallelism in `ibzip2`, and keep explicit output when `--test`
   is combined with an output path.
 - Enable 64-bit file offsets on 32-bit builds so files larger than 2/4 GiB can be read and indexed.
 - Reject bzip2 run lengths that overflow the block size and data blocks with an empty symbol map.
 - Distinguish empty from truncated bzip2 streams and verify the bzip2 stream CRC in the parallel reader.
   Accept EOF immediately after a complete EOS on non-seekable inputs instead of reporting the next stream as truncated.
 - Report a zero compressed offset from `ParallelBZ2Reader::tellCompressed`
   before the first read.
 - Decode concatenated bzip2 streams and verify the CRCs of imported indexes
   while decoding.
 - Reject imported bzip2 block indexes whose last block offsets are incomplete, whose decoded block
   sizes disagree with the data, or that cover only the first stream of a concatenated file.
 - Share the file-reader and core fixes from the rapidgzip core, including `BufferedFileReader` seek and
   cache behavior, non-seekable stream sizes, null-buffer skips, out-of-range `BufferViewFileReader` seeks,
   and resetting the eviction strategy in `clear()`.
 - Fix reads from Python file-like objects returning more data than requested
   and require writable C-contiguous buffers for Python `readinto`.
 - Support non-seekable Python file objects without `fileno`, keep caller-owned file descriptors open while detecting
   the input type, release callback references, propagate Python exceptions from file-like objects, make reader
   construction and close exception-safe, and release the GIL while joining the block finder.
 - Accept path-like and bytes objects for the file name in the standalone and parallel readers.
 - Fix writing to `/dev/null` when the file size cannot be determined.
 - Treat `-` as stdin or stdout in the `ibzip2` CLI, and avoid decoding the
   whole input just to print verbose range information.
 - Retry interrupted writes and avoid a lost reader-thread wakeup for non-seekable inputs. Check the compressor
   chunk length before scanning for a block magic and restrict the packed-MTF NEON path to little-endian targets.
 - Validate parallel bzip2 block offsets before updating the block finder, reject invalid Huffman codes
   and block selectors with descriptive errors, and do not require the decoded block to end before the next candidate.
 - Fix block-zero prefetching, keep rethrown worker exceptions alive in the shared block fetcher, and
   keep the parallel readers usable after joining threads.
 - Report a non-seekable empty input as EOF, reject imported indexes that omit the first data block,
   and verify the stream CRC after seeking back to the start.
 - Propagate buffer-acquisition failures and conversion errors from Python file-like objects, and
   validate the requested parallelization before starting worker threads.

## API

 - Widen file, bit, block, and chunk offsets to 64 bit where they were still `size_t`. Block finders
   now return `std::optional<uint64_t>` instead of using `std::numeric_limits::max()` sentinels, and
   the compression block-offset callback takes 64-bit offsets.
 - Add type annotations to the Python wrappers using the `FileOrPath`, `IndexFile`, and `WritableBuffer` aliases.
 - Remove the `fileno` method from the Python readers.


# Version 1.7.0 built on 2025-07-21

 - This update now uses the same code base as the planned rapidgzip 0.15.0 and shares many of the fixes.
 - Fix a bug on native Windows with files > 4 GiB because `fstat` fails to return the file size for those.
 - Fix a bug on native Windows with files > 2 GiB because the `std::fseek` offset argument is signed 32-bit.
 - Increases minimum macOS requirement to 10.15.

# Version 1.6.0 built on 2024-02-22

 - Version 1.5.0 was based on the same code base as rapidgzip 0.6.0.
   This update now uses the same code base as the planned rapidgzip 0.13.0 and shares many of the fixes.
 - Fix a segmentation fault that only happens with Python 3.12 when recursively mounting nested bzip2
   files with ratarmount.
 - Suppress `Python memory allocator called without holding the GIL` errors with `PYTHONDEVMODE=1`.
 - Reuse the cached Huffman decoder from rapidgzip for ~25% speedup with a single core and ~10% speedup
   with full parallelization over all virtual cores. The parallel version profits less because SMT
   already did a good job hiding the slowness of the decoder.

# Version 1.5.0 built on 2023-05-29

 - Fix wrong version number returned by `ibzip2 --version`.
 - Use the number of cores the process has affinity for as default parallelism.
 - Write verbose output enabled with the `-v` option to stderr instead of stdout.
 - Allow decompressing to `/dev/null` with ibzip2 for benchmarking purposes.
 - Add `--oss-attributions` to `ibzip2`.
 - Quit when SIGINT has been sent when called from Python.
 - Spawn threads only when needed instead of all at once at startup.
 - Avoid `std::regex` initialization during dlopen.

# Version 1.4.0 built on 2022-11-12

 - Add command line CLI entrypoint ibzip2 to be used as a standalone parallel bzip2 decoder as replacement for bzip2.
 - Add a `BZ2Reader::read` overload that takes a callback functor.
 - Add `io.SEEK_SET` as default value for the `seek` method's `whence` argument.
 - Fix segmentation fault when IndexedBzip2File failed to construct, e.g., because of a wrong argument type given.
 - Speed up magic bit string finder 9-fold.
 - Refactored a lot of code in order to build pragzip on top of the indexed_bzip2 backend.
 - Migrate to pyproject.toml installation method.

# Version 1.3.1 built on 2021-12-23

 - Fix `std::logic_error` exception for certain files when using the parallel decoder.

# Version 1.3.0 built on 2021-09-15

 - Add support and wheels for macOS and Windows additionally to Linux.
 - Build and upload Conda packages for Linux, Windows, and macOS.
 - Add `open` method for compatibility to `bzip2`, `gzip`, and other similar modules.
 - Add support for pure Python file-like objects without a fileno like BytesIO.

# Version 1.2.0 built on 2021-06-27

 - Fix corrupted data for concatenated bzip2 streams in one bzip2 file in serial BZ2Reader.
 - Add C++17 threaded parallel bzip2 block decoder which is used when constructing
   `IndexedBzip2File` with argument `parallelization` != 1.
 - Provide `readline`, `readlines`, `peek` methods by inheriting from `BufferedReader`.
 - Add `available_block_offsets`, `block_offsets_complete`, and `size` method.
 - Do not build index when seeking to current position.

# Version 1.1.2 built on 2020-07-04

 - Fix `tell` method.

# Version 1.1.1 built on 2020-04-12

 - Refactor code.
 - Fix endless loop caused by failing stream CRC check after using `set_block_offsets` and seeking to the end.

# Version 1.1.0 built on 2019-12-08

 - Fix broken `set_block_offsets, `block_offsets`.
 - Add forgotten `tell_compressed`.

# Version 1.0.0 built on 2019-12-08

 - First hopefully stable version.
