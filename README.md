<div align="center">

![](https://raw.githubusercontent.com/mxmlnkn/librapidarchive/HEAD/results/librapidarchive.svg)

# Parallel Random Access to bzip2, gzip (and hopefully more in the future)

[![License](https://img.shields.io/badge/license-MIT-blue.svg)](http://opensource.org/licenses/MIT)
[![C++ Code Checks](https://github.com/mxmlnkn/librapidarchive/actions/workflows/test-cpp.yml/badge.svg)](https://github.com/mxmlnkn/librapidarchive/actions/workflows/test-cpp.yml)
![C++23](https://img.shields.io/badge/C++-23-blue.svg)
[![Discord](https://img.shields.io/discord/783411320354766878?label=discord)](https://discord.gg/Wra6t6akh2)
[![Telegram](https://img.shields.io/badge/Chat-Telegram-%2330A3E6)](https://t.me/joinchat/FUdXxkXIv6c4Ib8bgaSxNg)

</div>

This repository contains the code for the [`indexed_bzip2`](python/indexed_bzip2) / `ibzip2` and [`rapidgzip`](https://github.com/mxmlnkn/rapidgzip) Python modules.
Both are built upon the same basic architecture to enable block-parallel decoding based on prefetching and caching.

<div align="center">

# rapidgzip

[![Changelog](https://img.shields.io/badge/Changelog-Markdown-blue)](https://github.com/mxmlnkn/librapidarchive/blob/HEAD/python/rapidgzip/CHANGELOG.md)
[![PyPI version](https://badge.fury.io/py/rapidgzip.svg)](https://badge.fury.io/py/rapidgzip)
[![Python Version](https://img.shields.io/pypi/pyversions/rapidgzip)](https://pypi.org/project/rapidgzip/)
[![PyPI Platforms](https://img.shields.io/badge/pypi-linux%20%7C%20macOS%20%7C%20Windows-brightgreen)](https://pypi.org/project/rapidgzip/)
[![Downloads](https://static.pepy.tech/badge/rapidgzip/month)](https://pepy.tech/project/rapidgzip)

![](https://raw.githubusercontent.com/mxmlnkn/librapidarchive/HEAD/results/asciinema/rapidgzip-ibzip2-comparison.gif)

</div>

This module provides: 
 - a `rapidgzip` command line tool for parallel decompression of gzip files and parallel BGZF
   compression with a similar command line interface to `gzip` so that it can be used as a replacement.
   Use `rapidgzip -z -P N --block-size KiB input` to create BGZF, the recommended format for parallel
   decompression and seeking. BGZF's 16-bit block-size field limits the uncompressed block size to 64 KiB.
 - a `rapidgzip.open` Python method for reading and seeking inside gzip files using multiple threads for a speedup of **21** over the built-in gzip module using a 12-core processor.

The random seeking support is similar to the one provided by [indexed_gzip](https://github.com/pauldmccarthy/indexed_gzip), and the parallel capabilities are effectively a working version of [pugz](https://github.com/Piezoid/pugz), which is only a concept and only works with a limited subset of file contents, namely non-binary (ASCII characters 0 to 127) compressed files.

<div align="center">

[![Rapidgzip scaling benchmark on the Silesia corpus](results/benchmarks/rapidgzip-v0.17.0-2026-12/plots/rapidgzip-version-comparison-silesia.png)](https://raw.githubusercontent.com/mxmlnkn/librapidarchive/HEAD/results/benchmarks/rapidgzip-v0.17.0-2026-12/plots/rapidgzip-version-comparison-silesia.pdf)

</div>

The scaling comparison shows pragzip/rapidgzip 0.5.0, 0.8.1, 0.9.0, and 0.17.0 on the Silesia corpus compressed as a single 54 GB gzip stream for the highest core counts, measured on a 2x AMD EPYC 7702 node with 128 cores.
The 0.15.0 release (not shown here) likely fixed the scaling issues for 64 cores and more while the 0.17.0 release fixed the slowdown in the range of 2-16 cores giving over +100% speedup for two cores on FASTQ.

<div align="center">

[![Rapidgzip scaling benchmark on the FASTQ corpus](results/benchmarks/rapidgzip-v0.17.0-2026-12/plots/rapidgzip-version-comparison-fastq.png)](https://raw.githubusercontent.com/mxmlnkn/librapidarchive/HEAD/results/benchmarks/rapidgzip-v0.17.0-2026-12/plots/rapidgzip-version-comparison-fastq.pdf)

</div>

[**See here for all 2026 benchmark plots and descriptions.**](results/benchmarks/rapidgzip-v0.17.0-2026-12/README.md)

[**See here for the dedicated repository and ReadMe.**](https://github.com/mxmlnkn/rapidgzip#readme)

A paper describing the implementation details and showing the scaling behavior with up to 128 cores has been [accepted](https://www.hpdc.org/2023/program/technical-sessions/) in [ACM HPDC'23](https://www.hpdc.org/2023/), The 32nd International Symposium on High-Performance Parallel and Distributed Computing.
If you use this software for your scientific publication, please cite it as stated [here](python/rapidgzip#citation).
The author's version can be found [here](<results/paper/Knespel, Brunst - 2023 - Rapidgzip - Parallel Decompression and Seeking in Gzip Files Using Cache Prefetching.pdf>) and the accompanying presentation [here](results/Presentation-2023-06-22.pdf).


<div align="center">

# indexed_bzip2 / ibzip2

[![Changelog](https://img.shields.io/badge/Changelog-Markdown-blue)](https://github.com/mxmlnkn/librapidarchive/blob/HEAD/python/indexed_bzip2/CHANGELOG.md)
[![PyPI version](https://badge.fury.io/py/indexed-bzip2.svg)](https://badge.fury.io/py/indexed-bzip2)
[![Python Version](https://img.shields.io/pypi/pyversions/indexed_bzip2)](https://pypi.org/project/indexed-bzip2/)
[![PyPI Platforms](https://img.shields.io/badge/pypi-linux%20%7C%20macOS%20%7C%20Windows-brightgreen)](https://pypi.org/project/indexed-bzip2/)
[![Downloads](https://static.pepy.tech/badge/indexed-bzip2/month)](https://pepy.tech/project/indexed-bzip2)
<br>
[![Conda Platforms](https://img.shields.io/conda/v/conda-forge/indexed_bzip2?color=brightgreen)](https://anaconda.org/conda-forge/indexed_bzip2)
[![Conda Platforms](https://img.shields.io/conda/pn/conda-forge/indexed_bzip2?color=brightgreen)](https://anaconda.org/conda-forge/indexed_bzip2)

</div>

This module provides:
  - an `ibzip2` command line tool to decompress bzip2 files in parallel and to compress them in parallel with a similar command line interface to `bzip2` so that it can be used as a replacement.
    `ibzip2 -z -P N --level 9 input` writes concatenated independent bzip2 streams, which GNU bzip2 and `ibzip2` accept as one file.
  - an `ibzip2.open` Python method for reading and seeking inside bzip2 files using multiple threads, reaching more than **30x** the bandwidth of Python's built-in `bz2` module on Silesia-20x and CTU-13 on a 12-core / 24-thread processor.
    Compared with 1.7.0, the 2.0.0 decoder is **2-8x** faster depending on dataset and thread count.

The parallel decompression capabilities are similar to [lbzip2](https://github.com/kjn/lbzip2) but with a more permissive license and with support to be used as a library with random seeking capabilities similar to [seek-bzip2](https://github.com/galaxyproject/seek-bzip2).

<div align="center">

![Concatenated Silesia bzip2 decoding benchmark](https://raw.githubusercontent.com/mxmlnkn/librapidarchive/HEAD/results/benchmarks/indexed_bzip2-2.0.0/data-2026-11-16/Ryzen-9-3900X-silesia-20x.png)

</div>

The plot compares `indexed_bzip2` 2.0.0 with 1.7.0 and the usual reference decoders on 20x concatenated Silesia dataset on an AMD Ryzen 9 3900X with 12 physical cores and 24 hardware threads. The concatenation is necessary because Silesia alone is too small to show scaling for large datasets as it takes less than a second to decompress.

[**See here for the full benchmarks over more datasets and processors.**](results/benchmarks/indexed_bzip2-2.0.0/README.md)

[**See here for the extended Readme.**](python/indexed_bzip2#readme)


# Naming

The CMake options have been prefixed with `librapidarchive`.
This [difficult decision](https://github.com/mxmlnkn/librapidarchive/pull/22#discussion_r2249989703) came about because neither `RAPIDGZIP_` nor `IBZIP2_` would have made sense.
I needed an umbrella name for both, and possibly further compression formats such as LZ4 and ZIP in the future.
I aim for something akin to [libarchive](https://github.com/libarchive/libarchive), but with support for parallelized decompression and constant-time seeking instead of streaming extraction because it is to be used as a backend for [ratarmount](https://github.com/mxmlnkn/ratarmount).

The project started inside the [ratarmount](https://github.com/mxmlnkn/ratarmount) as a random-seekable bzip2 backend.
After troubles with compiling a Python C-extension and after noticing that this backend might also find usage on its own, I created the [`indexed_bzip2`](https://github.com/mxmlnkn/librapidarchive) repository, following the naming scheme of [`indexed_gzip`](https://github.com/pauldmccarthy/indexed_gzip) to make it easily discoverable, e.g., in the PyPI search.
After adding novel parallelized and seekable gzip decompression support and shortly before publishing the [paper](https://doi.org/10.1145/3588195.3592992), I split off yet another repository and project called [rapidgzip](https://github.com/mxmlnkn/rapidgzip), which became more well-known than `indexed_bzip2`.

Reasons for not including `rapidgzip` in `indexed_bzip2`:

 - **Much** more complicated build setup with rpmalloc, zlib, and ISA-L, which might fail to build on more systems than `indexed_bzip2` when there are no wheels available.
   On the other hand, `indexed_bzip2` only requires building its own C++ header-only sources.
   These dependencies are also the reason for [failing to get it merged into Conda](https://github.com/conda-forge/staged-recipes/pull/23901) while Conda `indexed_bzip2` [exists](https://anaconda.org/conda-forge/indexed_bzip2).
 - The rapidgzip Python module binary is also almost 10x larger because of large precomputed lookup tables and templating.
 - Releases, especially on Github. Many recent changes were only for rapidgzip, not `indexed_bzip2`. It makes sense to have different releases for these projects and also to keep them on different Github release pages.
 - More visibility:
   - Similar to how none would guess that `bsdtar` is able to extract archives other than TAR, it makes no sense to expect something called `indexed_bzip2` to also work for gzip, etc. `libarchive`, which provides `bsdtar`, makes much more sense as a name.
   - They have different ReadMe files with different usages and benchmarks.
     Showing these top-level in the specialized repositories is nice.
 - Note that the Python package `rapidgzip` does not even bundle `indexed_bzip2`. It can even natively open bzip2 with `RapidGzipFile`, but this uses a different algorithm, which is less specialized to bzip2 and therefore has more memory overhead and might be slightly slower.
   Until this does not have feature and performance parity, it makes sense to have two projects.

Downsides:

 - I am not sure how well the `rapidgzip` and `indexed_bzip2` Python modules work when loaded at the same time.
   There may be name collisions resulting in problems. It might be best to make the namespace, currently `rapidgzip::`, adjustable and use something else for each Python package.
   Currently, I am sidestepping this issue in ratarmount by including `indexed_bzip2` in the `rapidgzip` Python package because it is trivial and low-overhead to do so. So, if you need to use both, depend on `rapidgzip` for now.
 - Contributions and attention are split between all these projects, also resulting in confusion.
   I have mitigated it somewhat by adding a pull request template on the rapidgzip repository pointing to `indexed_bzip2`.

I think, in the future, I'll avoid starting new repositories and simply release specialized Packages from this one or even only alias Python packages, which point to / depend on `rapidgzip` or a hypothetical `librapidarchive`.


# License

Licensed under either of

 * Apache License, Version 2.0, ([LICENSE-APACHE](LICENSE-APACHE) or http://www.apache.org/licenses/LICENSE-2.0)
 * MIT license ([LICENSE-MIT](LICENSE-MIT) or http://opensource.org/licenses/MIT)

at your option.

### Contribution

Unless you explicitly state otherwise, any contribution intentionally submitted
for inclusion in the work by you, as defined in the Apache-2.0 license, shall be dual licensed as above, without any
additional terms or conditions.

# AI disclosure

Parts of the indexed_bzip2 2.0.0 work, including code, tests, benchmark tooling, plots, and documentation,
were generated with AI assistance (DeepSeek V4.1 Flash) and reviewed by the maintainer. The AI-generated
performance reports, including failed experiments, are under [`results/ai`](results/ai). As before, correctness
is checked by the test suite, fuzzing, ASAN/UBSAN/TSan, and checksum comparisons against reference decoders.
