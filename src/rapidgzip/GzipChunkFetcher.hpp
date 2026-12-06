#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

#include <zlib.h>

#include <core/BlockFetcher.hpp>
#include <core/BlockMap.hpp>
#include <core/common.hpp>
#include <core/FasterVector.hpp>

#include "chunkdecoding/Bzip2Chunk.hpp"
#include "chunkdecoding/GzipChunk.hpp"
#include "AdaptiveChunkSchedule.hpp"
#include "ChunkData.hpp"
#include "GzipBlockFinder.hpp"
#include "WindowMap.hpp"


namespace rapidgzip
{
template<typename T_FetchingStrategy,
         typename T_ChunkData = ChunkData>
class GzipChunkFetcher final :
    public BlockFetcher<GzipBlockFinder, T_ChunkData, T_FetchingStrategy>
{
public:
    using FetchingStrategy = T_FetchingStrategy;
    using ChunkData = T_ChunkData;
    using ChunkConfiguration = typename ChunkData::Configuration;
    using BaseType = BlockFetcher<GzipBlockFinder, ChunkData, FetchingStrategy>;
    using SharedWindow = WindowMap::SharedWindow;
    using SharedDecompressedWindow = std::shared_ptr<const FasterVector<uint8_t> >;
    using WindowView = VectorView<uint8_t>;
    using BlockFinder = typename BaseType::BlockFinder;
    struct MarkerReplacement
    {
        std::shared_ptr<ChunkData> chunkData;
        std::future<void> future;
    };
    /* Keyed by object identity, not by block offset. Two differently decoded chunk objects can share the
     * same encoded offset after a schedule change, and the second object still needs its own applyWindow.
     * The value keeps the owning shared_ptr: the task lambda holds a reference only while the task runs,
     * but the entry can outlive completion. Dropping the last reference then would let a new ChunkData
     * reuse the same address as the pointer key. The map reference pins the key until the entry is erased.
     * With up to 256 workers the number of in-flight replacements can reach several hundred, so use a
     * hash map and reserve for the expected maximum instead of a tree. Iteration order is not used. */
    using PostProcessingFutures = std::unordered_map<const ChunkData*, MarkerReplacement>;
    using UniqueSharedFileReader = std::unique_ptr<SharedFileReader>;
    using ProcessChunk = std::function<void( const std::shared_ptr<const ChunkData>& /* chunk */,
                                             FasterVector<uint8_t>                   /* lastWindow */ )>;

    static constexpr bool REPLACE_MARKERS_IN_PARALLEL = true;

    struct Statistics :
        public ChunkData::Statistics
    {
    public:
        using BaseType = typename ChunkData::Statistics;

    public:
        void
        merge( const ChunkData& chunkData )
        {
            const std::scoped_lock lock( mutex );
            BaseType::merge( chunkData.statistics );
            preemptiveStopCount += chunkData.stoppedPreemptively ? 1 : 0;
        }

    public:
        /** Using C++20, we would be able to use std::atomic<double> instead of the mutex! Same for other tracking. */
        mutable std::mutex mutex;
        uint64_t preemptiveStopCount{ 0 };
        std::atomic<uint64_t> directWindowPublishCount{ 0 };
        std::atomic<uint64_t> decompressedWindowCount{ 0 };
        double queuePostProcessingDuration{ 0 };
    };

public:
    GzipChunkFetcher( UniqueSharedFileReader       sharedFileReader,
                      std::shared_ptr<BlockFinder> blockFinder,
                      std::shared_ptr<BlockMap>    blockMap,
                      std::shared_ptr<WindowMap>   windowMap,
                      size_t                       parallelization ) :
        BaseType( blockFinder, parallelization ),
        m_sharedFileReader( std::move( sharedFileReader ) ),
        m_blockFinder( std::move( blockFinder ) ),
        m_blockMap( std::move( blockMap ) ),
        m_windowMap( std::move( windowMap ) ),
        m_isBgzfFile( m_blockFinder->fileType() == FileType::BGZF ),
        m_ratioTracker( std::max<size_t>( 8, parallelization == 0 ? availableCores() : parallelization ) )
    {
        if ( !m_sharedFileReader ) {
            throw std::invalid_argument( "Shared file reader must be valid!" );
        }
        if ( !m_blockMap ) {
            throw std::invalid_argument( "Block map must be valid!" );
        }
        if ( !m_windowMap ) {
            throw std::invalid_argument( "Window map must be valid!" );
        }

        if ( m_windowMap->empty() ) {
            const auto firstBlockInStream = m_blockFinder->get( 0 );
            if ( !firstBlockInStream ) {
                throw std::logic_error( "The block finder is required to find the first block itself!" );
            }
            m_windowMap->emplace( *firstBlockInStream, {}, CompressionType::NONE );
        }

        /* Adaptive spacing only applies to speculative block offsets. BGZF offsets are exact, so changing the
         * spacing cannot help there. It works with and without index retention because changing the spacing
         * only affects offsets that have not been generated yet. */
        m_adaptiveChunkSizing = !m_isBgzfFile;
    }

    ~GzipChunkFetcher() override
    {
        m_cancelThreads = true;
        /* Free the cached chunks while the worker threads are still alive so that the heaps of those threads
         * collect the cross-thread frees when they exit. Freeing them after joining leaves the blocks in
         * deferred free lists of heaps no thread owns anymore. */
        this->clearCache();
        this->stopThreadPool();

        if ( BaseType::m_showProfileOnDestruction ) {
            const auto formatCount =
                [] ( const uint64_t count )
                {
                    auto result = std::to_string( count );
                    std::string delimited;
                    static constexpr size_t DIGIT_GROUP_SIZE = 3;
                    delimited.reserve( result.size()
                                       + ( result.empty() ? 0 : ( result.size() - 1 ) / DIGIT_GROUP_SIZE ) );
                    for ( size_t i = 0; i < result.size(); ++i ) {
                        const auto distanceFromBack = result.size() - i;
                        if ( ( i > 0 ) && ( distanceFromBack % 3 == 0 ) ) {
                            delimited.push_back( '\'' );
                        }
                        delimited.push_back( result[i] );
                    }
                    return delimited;
                };


            const auto totalDecompressedCount = m_statistics.nonMarkerCount + m_statistics.markerCount;

            std::stringstream out;
            out << std::boolalpha;
            out << "[GzipChunkFetcher::GzipChunkFetcher] First block access statistics:\n";
            out << "    Speculative decode failures              : " << m_statistics.falsePositiveCount << "\n";
            out << "    Time spent in block finder               : " << m_statistics.blockFinderDuration << " s\n";
            out << "    Time spent decoding with custom inflate  : " << m_statistics.decodeDuration << " s\n";
            out << "    Time spent decoding with inflate wrapper : " << m_statistics.decodeDurationInflateWrapper
                << " s\n";
            out << "    Time spent decoding with ISA-L           : " << m_statistics.decodeDurationIsal << " s\n";
            out << "    Time spent allocating buffers            : " << m_statistics.appendAllocationDuration << " s\n";
            out << "    Time spent copying decoded data          : " << m_statistics.appendCopyDuration << " s\n";
            out << "    Time spent appending marker buffers      : " << m_statistics.markerAppendDuration << " s\n";
            out << "    Time spent replacing markers             : " << m_statistics.replaceMarkersDuration << " s\n";
            out << "    Time spent extracting windows            : " << m_statistics.windowExtractionDuration << " s\n";
            out << "    Time spent counting newlines             : " << m_statistics.newlineCountDuration << " s\n";
            out << "    Time spent computing the checksum        : " << m_statistics.computeChecksumDuration << " s\n";
            out << "    Time spent queuing post-processing       : " << m_statistics.queuePostProcessingDuration
                << " s\n";
            out << "    Total decompressed bytes                 : " << formatCount( totalDecompressedCount ) << "\n";
            out << "    Non-marker symbols                       : " << formatCount( m_statistics.nonMarkerCount );
            if ( totalDecompressedCount > 0 ) {
                out << " (" << static_cast<double>( m_statistics.nonMarkerCount )
                               / static_cast<double>( totalDecompressedCount ) * 100
                    << " %)";
            }
            out << "\n";
            out << "    Replaced marker symbol buffers           : " << formatCount( m_statistics.markerCount );
            if ( totalDecompressedCount > 0 ) {
                out << " (" << static_cast<double>( m_statistics.markerCount )
                               / static_cast<double>( totalDecompressedCount ) * 100
                    << " %)";
            }
            out << "\n";
            /* realMarkerCount can be zero if computation is disabled because it is too expensive. */
            if ( m_statistics.realMarkerCount > 0 ) {
                out << "    Actual marker symbol count in buffers    : " << formatCount( m_statistics.realMarkerCount );
                if ( m_statistics.markerCount > 0 ) {
                    out << " (" << static_cast<double>( m_statistics.realMarkerCount )
                                   / static_cast<double>( m_statistics.markerCount ) * 100
                        << " %)";
                }
                out << "\n";
            }
            out << "    Chunks exceeding max. compression ratio  : " << m_statistics.preemptiveStopCount << "\n";
            out << "    Size exceeding chunks markers replaced   : " << m_statistics.sizeLimitReductionCount << "\n";
            out << "    Replace markers with >= 32 KiB window    : " << m_statistics.applyFullWindowCount << "\n";
            out << "    Replace markers with < 32 KiB window     : " << m_statistics.applyShortWindowCount << "\n";
            out << "    Chunks publishing windows asynchronously : " << m_statistics.directWindowPublishCount << "\n";
            out << "    Windows decompressed on main thread      : " << m_statistics.decompressedWindowCount << "\n";
            out << "    Adaptive chunk schedule updates          : "
                << BaseType::statistics().chunkScheduleUpdateCount << "\n";
            out << "    BGZF file                                : " << m_isBgzfFile << "\n";

            std::cerr << std::move( out ).str();
        }
    }

    /**
     * @param offset The current offset in the decoded data. (Does not have to be a block offset!)
     * Does not return the whole BlockInfo object because it might not fit the chunk from the cache
     * because of dynamic chunk splitting. E.g., when the BlockMap already contains the smaller split
     * chunks while the cache still contains the unsplit chunk.
     */
    [[nodiscard]] std::optional<std::pair</* decoded offset */ size_t, std::shared_ptr<ChunkData> > >
    get( uint64_t offset )
    {
        /* In case we already have decoded the block once, we can simply query it from the block map and the fetcher. */
        auto blockInfo = m_blockMap->findDataOffset( offset );
        if ( blockInfo.contains( offset ) ) {
            return getIndexedChunk( offset, blockInfo );
        }

        /* If the requested offset lies outside the last known block, then we need to keep fetching the next blocks
         * and filling the block- and window map until the end of the file is reached or we found the correct block. */
        std::shared_ptr<ChunkData> chunkData;
        for ( ; !blockInfo.contains( offset ); blockInfo = m_blockMap->findDataOffset( offset ) ) {
            chunkData = processNextChunk();
            if ( !chunkData ) {
                return std::nullopt;
            }
        }
        return std::make_pair( blockInfo.decodedOffsetInBytes, chunkData );
    }

    /**
     * Sets a default ChunkData::Configuration to be used for initializing the argument given to the static
     * @ref decodeBlock implementation. Many members will not have an effect and will be overwritten though:
     * encodedOffsetInBits, (more?). The overwritten members have become fewer over the years.
     */
    void
    setChunkConfiguration( const ChunkConfiguration configuration )
    {
        const std::scoped_lock lock{ m_chunkConfigurationMutex };
        m_chunkConfiguration = configuration;
    }

    /**
     * Waits for in-flight marker replacements before clearing the caches.
     */
    void
    clearCache() override
    {
    #ifdef WITH_PYTHON_SUPPORT
        const ScopedGILUnlock unlockedGIL;
    #endif
        for ( auto& [chunk, replacement] : m_markersBeingReplaced ) {
            (void)chunk;
            if ( replacement.future.valid() ) {
                try {
                    replacement.future.get();
                } catch ( const std::exception& ) {
                    /* Errors are rethrown when the chunk is requested directly. */
                }
            }
        }
        m_markersBeingReplaced.clear();
        BaseType::clearCache();
    }

    /**
     * Add a callback which will be called for first seen chunks after they have been fully post-processed.
     * At this point of the algorithm, the offsets and windows of this chunk were added to the indexes.
     * As this is run on the orchestrator thread, it should not be compute-intensive. Compute-intensive stuff
     * should be processed inside ChunkData::applyWindow, which can be used as generic post-processing after
     * adjusting ChunkData::hasBeenPostProcessed. The results computed in parallel inside applyWindow and stored
     * inside ChunkData members can then be moved out into an index with an indexing callback added here.
     */
    void
    addChunkIndexingCallback( ProcessChunk processChunk )
    {
        m_indexFirstSeenChunkCallbacks.emplace_back( std::move( processChunk ) );
    }

private:
    [[nodiscard]] std::pair</* decoded offset */ size_t, std::shared_ptr<ChunkData> >
    getIndexedChunk( const uint64_t             offset,
                     const BlockMap::BlockInfo& blockInfo )
    {
        const auto blockOffset = blockInfo.encodedOffsetInBits;
        /* Try to look up the offset based on the offset of the unsplit block.
         * Do not use BaseType::get because it has too many side effects. Even if we know that the cache
         * contains the chunk, the access might break the perfect sequential fetching pattern because
         * the chunk was split into multiple indexes in the fetching strategy while we might now access
         * an earlier index, e.g., chunk 1 split into 1,2,3, then access offset belonging to split chunk 2. */
        if ( const auto unsplitBlock = m_unsplitBlocks.find( blockOffset );
             ( unsplitBlock != m_unsplitBlocks.end() ) && ( unsplitBlock->second != blockOffset ) )
        {
            if ( const auto chunkData = BaseType::cache().get( unsplitBlock->second ); chunkData ) {
                /* This will get the first split subchunk but this is fine because we only need the
                 * decodedOffsetInBytes from this query. Normally, this should always return a valid optional! */
                auto unsplitBlockInfo = m_blockMap->getEncodedOffset( ( *chunkData )->encodedOffsetInBits );
                if ( unsplitBlockInfo
                     /* Test whether we got the unsplit block or the first split subchunk from the cache. */
                     && ( blockOffset >= ( *chunkData )->encodedOffsetInBits )
                     && ( blockOffset < ( *chunkData )->encodedOffsetInBits + ( *chunkData )->encodedSizeInBits ) )
                {
                    if ( ( *chunkData )->containsMarkers() ) {
                        std::stringstream message;
                        message << "[GzipChunkFetcher] Did not expect to get results with markers! "
                                << "Requested offset: " << formatBits( offset ) << " found to belong to chunk at: "
                                << formatBits( blockOffset ) << ", found matching unsplit block with range ["
                                << formatBits( ( *chunkData )->encodedOffsetInBits ) << ", "
                                << formatBits( ( *chunkData )->encodedOffsetInBits
                                               + ( *chunkData )->encodedSizeInBits ) << "] in the list of "
                                << m_unsplitBlocks.size() << " unsplit blocks.";
                        throw std::logic_error( std::move( message ).str() );
                    }
                    return std::make_pair( unsplitBlockInfo->decodedOffsetInBytes, *chunkData );
                }
            }
        }

        /* Get block normally */
        auto chunkData = getBlock( blockInfo.encodedOffsetInBits, blockInfo.blockIndex );
        if ( chunkData && chunkData->containsMarkers() ) {
            auto lastWindow = m_windowMap->get( chunkData->encodedOffsetInBits );
            std::stringstream message;
            message << "[GzipChunkFetcher] Did not expect to get results with markers because the offset already "
                    << "exists in the block map!\n"
                    << "    Requested decompressed offset: " << formatBytes( offset )
                    << " found to belong to chunk at: "
                    << formatBits( blockOffset ) << " with range ["
                    << formatBits( chunkData->encodedOffsetInBits ) << ", "
                    << formatBits( chunkData->encodedOffsetInBits + chunkData->encodedSizeInBits ) << "].\n"
                    << "    Window size for the chunk offset: "
                    << ( lastWindow ? std::to_string( lastWindow->decompressedSize() ) : "no window" ) << ".";
            throw std::logic_error( std::move( message ).str() );
        }

        return std::make_pair( blockInfo.decodedOffsetInBytes, std::move( chunkData ) );
    }

    [[nodiscard]] std::shared_ptr<ChunkData>
    processNextChunk()
    {
        if ( m_blockMap->finalized() ) {
            return {};
        }

        const auto nextBlockOffset = m_blockFinder->get( m_nextUnprocessedBlockIndex );

        if ( const auto inputFileSize = m_sharedFileReader->size();
             !nextBlockOffset ||
             ( inputFileSize && ( *inputFileSize > 0 ) && ( *nextBlockOffset >= *inputFileSize * BYTE_SIZE ) ) )
        {
            m_blockMap->finalize();
            m_blockFinder->finalize();
            return {};
        }

        auto chunkData = getBlock( *nextBlockOffset, m_nextUnprocessedBlockIndex );

        /* Because this is a new block, it might contain markers that we have to replace with the window
         * of the last block. The very first block should not contain any markers, ensuring that we
         * can successively propagate the window through all blocks. */
        auto sharedLastWindow = m_windowMap->get( *nextBlockOffset );
        if ( !sharedLastWindow ) {
            std::stringstream message;
            message << "The window of the last block at " << formatBits( *nextBlockOffset )
                    << " should exist at this point!";
            throw std::logic_error( std::move( message ).str() );
        }
        if ( sharedLastWindow->compressionType() != CompressionType::NONE ) {
            ++m_statistics.decompressedWindowCount;
        }
        const auto lastWindow = sharedLastWindow->decompress();

        /* Post-process chunk. */
        if constexpr ( REPLACE_MARKERS_IN_PARALLEL ) {
            waitForReplacedMarkers( chunkData, lastWindow );
        } else {
            chunkData->applyWindowAndPostProcess( *lastWindow, chunkData->windowCompressionType() );
        }

        /* Care has to be taken that we store the correct block offset not the speculative possible range!
         * This call corrects encodedSizeInBits, which only contains a guess from finalize().
         * This should only be called after post-processing has finished because encodedSizeInBits is also
         * used in windowCompressionType() during post-processing to compress the windows. */
        chunkData->setEncodedOffset( *nextBlockOffset );
        /* Should only happen when encountering EOF during decodeBlock call. */
        if ( chunkData->encodedSizeInBits == 0 ) {
            m_blockMap->finalize();
            m_blockFinder->finalize();
            return {};
        }

        appendSubchunksToIndexes( chunkData, chunkData->subchunks(), *lastWindow );

        m_statistics.merge( *chunkData );
        maybeUpdateChunkSchedule( *chunkData );

        return chunkData;
    }

    void
    maybeUpdateChunkSchedule( const ChunkData& chunkData )
    {
        if ( !m_adaptiveChunkSizing ) {
            return;
        }

        m_ratioTracker.record( { chunkData.encodedSizeInBits,
                                 chunkData.decodedSizeInBytes,
                                 chunkData.stoppedPreemptively } );
        if ( !m_ratioTracker.shouldUpdate() ) {
            return;
        }

        uint64_t maxDecompressedChunkSize{ 0 };
        {
            const std::scoped_lock lock{ m_chunkConfigurationMutex };
            maxDecompressedChunkSize = m_chunkConfiguration.maxDecompressedChunkSize;
        }
        /* Without a decoded-size limit, there is no reason to shrink chunks. */
        if ( maxDecompressedChunkSize == std::numeric_limits<uint64_t>::max() ) {
            m_ratioTracker.onUpdate();
            return;
        }

        const auto ratio = m_ratioTracker.ratio();
        if ( !( ratio > 0 ) ) {
            m_ratioTracker.onUpdate();
            return;
        }

        /* Aim below the preemptive stop threshold because the ratio fluctuates and a deflate block
         * boundary can overshoot a planned boundary. */
        const auto targetDecodedBytes = static_cast<double>( maxDecompressedChunkSize ) * 3.0 / 4.0;
        const auto defaultSpacingBytes = m_blockFinder->spacingInBits() / BYTE_SIZE;
        const auto currentSpacingInBits = m_blockFinder->currentSpacingInBits();
        const auto currentSpacingBytes = currentSpacingInBits / BYTE_SIZE;

        /* Very small chunks have too much per-chunk overhead. The encoded chunk size, not the decoded
         * one, determines the block finder and prefetch overhead. BZIP2 finds blocks much faster, so it
         * can profit from a smaller floor. */
        const auto minimumSpacingBytes =
            std::min<uint64_t>( defaultSpacingBytes,
                                m_blockFinder->fileType() == FileType::BZIP2 ? 32_Ki : 256_Ki );
        const auto idealSpacingBytes = targetDecodedBytes / ratio;

        /* Only use divisors of the configured chunk size. This also works for non-power-of-two chunk
         * sizes such as 3 MiB, while still ensuring that finer schedules share boundaries with coarser
         * ones. */
        auto targetSpacingBytes = defaultSpacingBytes;
        while ( ( static_cast<double>( targetSpacingBytes ) > idealSpacingBytes )
                && ( targetSpacingBytes / 2 >= minimumSpacingBytes ) )
        {
            targetSpacingBytes /= 2;
        }
        /* A preemptive stop must never grow the spacing. */
        if ( m_ratioTracker.sawPreemptiveStop() ) {
            targetSpacingBytes = std::min( targetSpacingBytes, currentSpacingBytes );
        }

        const auto targetSpacingInBits = targetSpacingBytes * BYTE_SIZE;
        if ( targetSpacingInBits == currentSpacingInBits ) {
            m_ratioTracker.onUpdate();
            return;
        }

        m_blockFinder->setSpacingInBits( targetSpacingInBits );
        m_ratioTracker.onUpdate();
        this->incrementChunkScheduleUpdateCount();

        if ( BaseType::statisticsEnabled() ) {
            std::cerr << "[GzipChunkFetcher] Adaptive chunk schedule at " << m_nextUnprocessedBlockIndex
                      << ": " << defaultSpacingBytes / 1024 << " KiB default -> "
                      << targetSpacingBytes / 1024 << " KiB compressed"
                      << " (decoded target " << targetDecodedBytes / 1024 << " KiB, ratio "
                      << ratio << ")\n";
        }
    }

    void
    appendSubchunksToIndexes( const std::shared_ptr<const ChunkData>&          chunkData,
                              const std::vector<typename ChunkData::Subchunk>& subchunks,
                              const FasterVector<uint8_t>&                     lastWindow )
    {
        const auto t0 = now();

        /* Add chunk offsets to block map and block finder indexes. */
        for ( const auto& subchunk : subchunks ) {
            m_blockMap->push( subchunk.encodedOffset, subchunk.encodedSize, subchunk.decodedSize );
            m_blockFinder->insert( subchunk.encodedOffset + subchunk.encodedSize );
        }

        /* Point offsets of subchunks to large parent chunk so that it can be reused for seeking.
         * @note It might be cleaner to actually split the subchunks into chunks and insert those into the cache,
         *       but this might lead to cache spills! */
        if ( subchunks.size() > 1 ) {
            /* Notify the FetchingStrategy of the chunk splitting so that it correctly tracks index accesses. */
            BaseType::m_fetchingStrategy.splitIndex( m_nextUnprocessedBlockIndex, subchunks.size() );

            /* Get actual key in cache, which might be the partition offset! */
            const auto chunkOffset = chunkData->encodedOffsetInBits;
            const auto partitionOffset = m_blockFinder->partitionOffsetContainingOffset( chunkOffset );
            const auto lookupKey = !BaseType::test( chunkOffset ) && BaseType::test( partitionOffset )
                                   ? partitionOffset
                                   : chunkOffset;
            for ( const auto& subchunk : subchunks ) {
                /* This condition could be removed but makes the map slightly smaller. */
                if ( subchunk.encodedOffset != chunkOffset ) {
                    m_unsplitBlocks.emplace( subchunk.encodedOffset, lookupKey );
                }
            }
        }

        /* This should also work for multi-stream gzip files because encodedSizeInBits is such that it
         * points across the gzip footer and next header to the next deflate block. */
        const auto blockOffsetAfterNext = chunkData->encodedOffsetInBits + chunkData->encodedSizeInBits;

        /* Check for EOF again, but with blockOffsetAfterNext instead of nextBlockOffset. */
        if ( const auto inputFileSize = m_sharedFileReader->size();
             inputFileSize && ( *inputFileSize > 0 ) && ( blockOffsetAfterNext >= *inputFileSize * BYTE_SIZE ) )
        {
            m_blockMap->finalize();
            m_blockFinder->finalize();
        }

        m_nextUnprocessedBlockIndex += subchunks.size();
        if ( const auto insertedNextBlockOffset = m_blockFinder->get( m_nextUnprocessedBlockIndex );
             !m_blockFinder->finalized()
             && ( !insertedNextBlockOffset.has_value() || ( *insertedNextBlockOffset != blockOffsetAfterNext ) ) )
        {
            /* We could also keep track of the next block offset instead of the block index but then we would
             * have to do a bisection for each block to find the block index from the offset. */
            std::stringstream message;
            message << "Next block offset index is out of sync! Requested offset to index "
                    << m_nextUnprocessedBlockIndex;
            if ( insertedNextBlockOffset.has_value() ) {
                message << " and got " << *insertedNextBlockOffset;
            } else {
                message << " and did not get a value";
            }
            message << " but expected " << blockOffsetAfterNext;
            throw std::logic_error( std::move( message ).str() );
        }

        /* Emplace provided windows for subchunks into window map. */
        for ( const auto& subchunk : subchunks ) {
            /* Compute offset of the window >provided< by this subchunk, not the window >required< by this subchunk. */
            const auto windowOffset = subchunk.encodedOffset + subchunk.encodedSize;
            /* Explicitly reinsert what we already emplaced in waitForReplacedMarkers when calling getLastWindow,
             * but now the window should be compressed with sparsity applied! Thanks to the WindowMap being locked
             * and the windows being shared pointers, this should lead to no bugs, and the consistency check in
             * the WindowMap is also long gone, i.e., overwriting windows is allowed and now a required feature. */
            const auto existingWindow = m_windowMap->get( windowOffset );
            if ( subchunk.window ) {
                /* Do not overwrite empty windows signaling windows that are not required at all. */
                if ( !existingWindow || !existingWindow->empty() ) {
                    m_windowMap->emplaceShared( windowOffset, subchunk.window );
                }
            } else if ( !existingWindow ) {
                const auto nextDecodedWindowOffset = subchunk.decodedOffset + subchunk.decodedSize;
                m_windowMap->emplace( windowOffset, chunkData->getWindowAt( lastWindow, nextDecodedWindowOffset ),
                                      chunkData->windowCompressionType() );
                if ( BaseType::m_parallelization != 1 ) {
                    std::stringstream message;
                    message << "[Info] The subchunk window for offset " << formatBits( windowOffset )
                            << " is not compressed yet. Compressing it now might slow down the program.\n";
                #ifdef RAPIDGZIP_FATAL_PERFORMANCE_WARNINGS
                    throw std::logic_error( std::move( message ).str() );
                #else
                    std::cerr << std::move( message ).str();
                #endif
                }
            }
        }

        for ( const auto& callback : m_indexFirstSeenChunkCallbacks ) {
            callback( chunkData, lastWindow );
        }

        m_statistics.queuePostProcessingDuration += duration( t0 );
    }

    void
    waitForReplacedMarkers( const std::shared_ptr<ChunkData>& chunkData,
                            const SharedDecompressedWindow&   lastWindow )
    {
        using namespace std::chrono_literals;

        auto markerReplaceFuture = m_markersBeingReplaced.find( chunkData.get() );
        if ( ( markerReplaceFuture == m_markersBeingReplaced.end() ) && chunkData->hasBeenPostProcessed() ) {
            return;
        }

        const auto t0 = now();

        /* Not ready or not yet queued, so queue it and use the wait time to queue more marker replacements. */
        if ( markerReplaceFuture == m_markersBeingReplaced.end() ) {
            /* First, we need to emplace the last window or else we cannot queue further blocks. */
            markerReplaceFuture = queueChunkForPostProcessing( chunkData, lastWindow );
        }

        /* Check other enqueued marker replacements whether they are finished. */
        for ( auto it = m_markersBeingReplaced.begin(); it != m_markersBeingReplaced.end(); ) {
            if ( it == markerReplaceFuture ) {
                ++it;
                continue;
            }

            auto& future = it->second.future;
            if ( !future.valid() || ( future.wait_for( 0s ) == std::future_status::ready ) ) {
                /* Erase before get() so that a stored exception does not leave an invalid future in the map.
                 * A later call would then call get() on it again and mask the original exception. */
                auto futureToGet = std::move( future );
                it = m_markersBeingReplaced.erase( it );
                futureToGet.get();
            } else {
                ++it;
            }
        }

        queuePrefetchedChunkPostProcessing();
        m_statistics.queuePostProcessingDuration += duration( t0 );

        auto futureToGet = std::move( markerReplaceFuture->second.future );
        m_markersBeingReplaced.erase( markerReplaceFuture );
        futureToGet.get();
    }

    void
    queuePrefetchedChunkPostProcessing()
    {
        /* Trigger jobs for ready block data to replace markers. */
        const auto& cacheElements = this->prefetchCache().contents();
        std::vector<uint64_t> sortedOffsets( cacheElements.size() );
        std::transform( cacheElements.begin(), cacheElements.end(), sortedOffsets.begin(),
                        [] ( const auto& keyValue ) { return keyValue.first; } );
        std::sort( sortedOffsets.begin(), sortedOffsets.end() );
        for ( const auto triedStartOffset : sortedOffsets ) {
            const auto chunkData = cacheElements.at( triedStartOffset );

            /* Ignore blocks already enqueued for marker replacement. */
            if ( m_markersBeingReplaced.find( chunkData.get() ) != m_markersBeingReplaced.end() ) {
                continue;
            }

            /* Ignore ready blocks. Do this check after the enqueued check above to avoid race conditions
             * when checking for markers while replacing markers in another thread. */
            if ( chunkData->hasBeenPostProcessed() ) {
                continue;
            }

            /* Check for previous window. */
            if ( const auto sharedPreviousWindow = m_windowMap->get( chunkData->encodedOffsetInBits ) ) {
                if ( sharedPreviousWindow->compressionType() != CompressionType::NONE ) {
                    ++m_statistics.decompressedWindowCount;
                }
                queueChunkForPostProcessing( chunkData, sharedPreviousWindow->decompress() );
            }
        }
    }

    /**
     * Publishes the window required at @p windowOffset by @p chunkData if no window exists there yet.
     *
     * Window precedence:
     *  1. An empty window means that no window is required, e.g., at a gzip stream start or footer. It must
     *     never be replaced by a non-empty window.
     *  2. The final sparse/compressed window published by appendSubchunksToIndexes() is preferred over the
     *     early, non-sparse raw window published here.
     *  3. Otherwise, the first early raw window wins. This matters for random-access decodes, which may visit
     *     the same block offset several times.
     *
     * Therefore, this helper uses WindowMap::tryEmplace() and always inserts the raw window with
     * CompressionType::NONE. The sparse/compressed version is published later by appendSubchunksToIndexes().
     *
     * @return true if a window was inserted, i.e., no window existed for the offset.
     */
    template<typename PreviousWindow>
    bool
    publishLastWindow( const uint64_t        windowOffset,
                       const ChunkData&      chunkData,
                       const PreviousWindow& previousWindow ) const
    {
        if ( m_windowMap->get( windowOffset ) ) {
            return false;
        }

        if ( !chunkData.footers.empty()
             && ( chunkData.footers.back().blockBoundary.decodedOffset == chunkData.decodedSizeInBytes ) ) {
            /* Assuming / requiring that back-references cannot cross footer thresholds, we can emplace an
             * empty window into the window map if the chunk end coincides with a footer. Note that this single
             * special case is sufficient for BGZF files to never produce a non-empty window because:
             *  1. BGZF chunks are never split during decompression. Else, the windows at split boundaries
             *     would also have to be checked whether they coincide with a footer.
             *  2. Chunks always end on a footer or rather after the next gzip header.
             * Split boundaries are checked by finalizeWindowForLastSubchunk() instead. */
            return m_windowMap->tryEmplace( windowOffset, std::make_shared<WindowMap::Window>() );
        }

        /* Keep the critical path short by storing the raw, non-compressed window here. The sparse and compressed
         * version is published later by appendSubchunksToIndexes(). */
        return m_windowMap->tryEmplace(
            windowOffset,
            std::make_shared<WindowMap::Window>( chunkData.getLastWindow( previousWindow ), CompressionType::NONE ) );
    }

    typename PostProcessingFutures::iterator
    queueChunkForPostProcessing( const std::shared_ptr<ChunkData>& chunkData,
                                 SharedDecompressedWindow          previousWindow )
    {
        publishLastWindow( chunkData->encodedOffsetInBits + chunkData->encodedSizeInBits,
                           *chunkData, *previousWindow );

        return m_markersBeingReplaced.emplace(
            chunkData.get(),
            MarkerReplacement{
                chunkData,
                this->submitTaskWithHighPriority(
                    [chunkData, window = std::move( previousWindow )] () {
                        chunkData->applyWindowAndPostProcess( *window, chunkData->windowCompressionType() );
                    } ) } ).first;
    }

    /**
     * First, tries to look up the given block offset by its partition offset and then by its real offset.
     *
     * @param blockOffset The real block offset, not a guessed one, i.e., also no partition offset!
     *        This is important because this offset is stored in the returned ChunkData as the real one.
     */
    [[nodiscard]] std::shared_ptr<ChunkData>
    getBlock( const uint64_t blockOffset,
              const size_t   blockIndex )
    {
        const auto getPartitionOffsetFromOffset =
            [this] ( auto offset ) { return m_blockFinder->partitionOffsetContainingOffset( offset ); };
        const auto partitionOffset = getPartitionOffsetFromOffset( blockOffset );

        std::shared_ptr<ChunkData> chunkData;
        try {
            if ( BaseType::test( partitionOffset ) ) {
                chunkData = BaseType::get( partitionOffset, blockIndex, getPartitionOffsetFromOffset );
            }
        } catch ( const NoBlockInRange& ) {
            /* Trying to get the next block based on the partition offset is only a performance optimization.
             * It should succeed most of the time for good performance but is not required to and also might
             * sometimes not, e.g., when the deflate block finder failed to find any valid block inside the
             * partition, e.g., because it only contains fixed Huffman blocks. */
        }

        /* If we got a chunk matching the partition offset but the chunk does not match the actual desired offset,
         * then give a warning. No error, because below we simply request the actual offset directly in that case.
         * This warning will also appear when a chunk has preemptively quit decompressing, e.g., because the
         * compression ratio was too large. In that case, requests for the offset where the chunk has stopped,
         * will return the partition offset of the previous chunk and therefore will return a mismatching chunk.
         * Suppress this relative benign case.
         * @todo Get rid of the partition offset altogether and "simply" look in the chunk cache for ones where
         *       matchesEncodedOffset returns true. Note that this has problems when the chunk to test for has not
         *       yet found a viable start position. Therefore, it requires some locking and in the worst-case
         *       waiting or if we don't wait, it might result in the same chunk being decompressed twice, once
         *       as a prefetch starting from a guessed position and once as an on-demand fetch given the exact
         *       position. */
        if ( BaseType::statisticsEnabled() ) {
            if ( chunkData && !chunkData->matchesEncodedOffset( blockOffset ) && ( partitionOffset != blockOffset )
                 && ( m_statistics.preemptiveStopCount == 0 ) )
            {
                std::stringstream message;
                message << "[Info] Detected a performance problem. Decoding might take longer than necessary. "
                        << "Please consider opening a performance bug report with "
                        << "a reproducing compressed file. Detailed information:\n"
                        << "[Info] Found mismatching block. Need offset " << formatBits( blockOffset )
                        << ". Look in partition offset: " << formatBits( partitionOffset )
                        << ". Found possible range: ["
                        << formatBits( chunkData->encodedOffsetInBits ) << ", "
                        << formatBits( chunkData->maxEncodedOffsetInBits ) << "]\n";
            #ifdef RAPIDGZIP_FATAL_PERFORMANCE_WARNINGS
                throw std::logic_error( std::move( message ).str() );
            #else
                std::cerr << std::move( message ).str();
            #endif
            }
        }

        /* If we got no block or one with the wrong data, then try again with the real offset, not the
         * speculatively prefetched one. */
        if ( !chunkData
             || ( !chunkData->matchesEncodedOffset( blockOffset )
                  && ( partitionOffset != blockOffset ) ) )
        {
            try
            {
                /* This call given the exact block offset must always yield the correct data and should be equivalent
                 * to directly call @ref decodeBlock with that offset. */
                chunkData = BaseType::get( blockOffset, blockIndex, getPartitionOffsetFromOffset );
            } catch ( const EndOfFileReached& exception ) {
                std::cerr << "Unexpected end of file when getting block at " << formatBits( blockOffset )
                          << " (block index: " << blockIndex << ") on demand\n";
                throw exception;
            }
        }

        if ( !chunkData || ( chunkData->encodedOffsetInBits == std::numeric_limits<uint64_t>::max() ) ) {
            std::stringstream message;
            message << "Decoding failed at block offset " << formatBits( blockOffset ) << "!";
            throw std::domain_error( std::move( message ).str() );
        }

        if ( !chunkData->matchesEncodedOffset( blockOffset ) ) {
            /* This error should be equivalent to trying to start to decode from the requested blockOffset
             * and failing to do so. It should only happen when a previous decodeBlock call did not stop
             * on a deflate block boundary. */
            std::stringstream message;
            message << "Got wrong block to searched offset! Looked for " << blockOffset
                    << " and looked up cache successively for estimated offset "
                    << partitionOffset << " but got block with actual offset ";
            if ( chunkData->encodedOffsetInBits == chunkData->maxEncodedOffsetInBits ) {
                message << chunkData->encodedOffsetInBits;
            } else {
                message << "[" << chunkData->encodedOffsetInBits << ", " << chunkData->maxEncodedOffsetInBits << "]";
            }
            throw std::logic_error( std::move( message ).str() );
        }

        return chunkData;
    }

    /**
     * This is called in a threaded context! All member accesses must be thread-safe or locked!
     */
    [[nodiscard]] ChunkData
    decodeBlock( uint64_t blockOffset,
                 uint64_t nextBlockOffset ) const override
    {
        /* The decoded size of the block is only for optimization purposes. Therefore, we do not have to take care
         * of the correct ordering between BlockMap accesses and modifications (the BlockMap is still thread-safe). */
        const auto blockInfo = m_blockMap->getEncodedOffset( blockOffset );

        ChunkConfiguration chunkDataConfiguration;
        {
            const std::scoped_lock lock{ m_chunkConfigurationMutex };
            chunkDataConfiguration = m_chunkConfiguration;
        }
        chunkDataConfiguration.fileType = m_blockFinder->fileType();

        /* If we are a BGZF file and we have not imported an index, then we can assume the
         * window to be empty because we should only get offsets at gzip stream starts.
         * If we have imported an index, then the block finder will be finalized, and it might be
         * possible that offsets were chosen in the middle of gzip streams, which would require windows. */
        auto sharedWindow = m_windowMap->get( blockOffset );
        if ( !sharedWindow && m_isBgzfFile && !m_blockFinder->finalized() ) {
            sharedWindow = std::make_shared<WindowMap::Window>();
        }

        const auto expectedDecodedSize = blockInfo ? blockInfo->decodedSizeInBytes : std::optional<size_t>{};
        const auto hasInitialWindow = static_cast<bool>( sharedWindow );

        auto result = decodeBlock(
            m_sharedFileReader->clone(),
            blockOffset,
            /* untilOffset */
            ( blockInfo
              ? blockInfo->encodedOffsetInBits + blockInfo->encodedSizeInBits
              : nextBlockOffset ),
            std::move( sharedWindow ),
            expectedDecodedSize,
            m_cancelThreads,
            chunkDataConfiguration,
            /* untilOffsetIsExact */ blockInfo.has_value()
            || ( m_isBgzfFile && ( nextBlockOffset != std::numeric_limits<uint64_t>::max() ) ),
            /* window getter */ [this] ( uint64_t encodedOffsetInBits ) -> SharedDecompressedWindow
            {
                /**
                 * @note A more involved check could check all offsets in encodedOffsetInBits to maxEncodedOffsetInBits.
                 *       But, it is probably unnecessary complexity because that would only be necessary for
                 *       non-compressed deflate blocks, which in turn likely won't require a window anyway.
                 */
                if ( const auto sharedWindow2 = m_windowMap->get( encodedOffsetInBits ) ) {
                    return sharedWindow2->decompress();
                }
                return nullptr;
            } );

        /* If our chunk is valid, i.e., the last chunk ended at our begin offset, which we can check via
         * the WindowMap containing a window for our chunk begin offset, then publish our window here,
         * asynchronously, which skips the hop to the main thread waiting on us before publishing the window
         * in queueChunkForPostProcessing. For some reason, this seems to mostly help parallel CTU-13 decoding. */
        if ( result.encodedEndOffsetInBits != std::numeric_limits<uint64_t>::max() ) {
            if ( const auto previousWindow = m_windowMap->get( result.encodedOffsetInBits ) ) {
                /* Only publish here for speculative decodes. If blockInfo exists, the end offset is already known
                 * from an imported index or from a previously processed chunk, so the window is either already in
                 * the WindowMap or the main thread will publish it in queueChunkForPostProcessing(). This also
                 * avoids inserting new windows when random access visits an already indexed block again. */
                if ( !blockInfo.has_value() ) {
                    /* publishLastWindow() also handles footer boundaries and uses tryEmplace(), so a random-access
                     * decode visiting this offset again cannot overwrite an existing or more final window. */
                    if ( publishLastWindow( result.encodedEndOffsetInBits, result, *previousWindow ) ) {
                        ++m_statistics.directWindowPublishCount;
                    }
                }
                /* After inserting the non-compressed last window quickly to keep the critical path short,
                 * post-process the window fully, replacing all markers and compressing the window to save
                 * further scheduling overhead in the main thread. The main thread might even be able to
                 * save decompressing the window now. This can be seen as "Thread Pool -> Completed Tasks"
                 * almost halving for FASTQ files with -P 2! */
                if ( const auto decompressedPreviousWindow = previousWindow->decompress() ) {
                    result.applyWindowAndPostProcess( *decompressedPreviousWindow, result.windowCompressionType() );
                }
                /* Do not emplace the compressed subchunk windows into the window map. This way, the main thread
                 * and the next chunks can consume it without having to decompress it again. It is republished
                 * later by appendSubchunksToIndexes. */
            }
        }

        /* The wrapper path validates the decoded size, but without an initial window decoding starts at a
         * stream or member boundary and goes through the rapidgzip decoder instead. Imported BGZF indexes
         * have no windows for their first checkpoint, so validate that case here as well. A preemptive stop
         * is only legitimate when the input did not end there. */
        const auto fileSize = m_sharedFileReader->size();
        const auto fileSizeInBits = optional::transform(
            fileSize, [] ( const uintmax_t size ) { return static_cast<uint64_t>( size ) * BYTE_SIZE; } );
        const auto stoppedBeforeEof = !fileSizeInBits
                                      || ( result.encodedEndOffsetInBits < *fileSizeInBits );
        if ( expectedDecodedSize && !hasInitialWindow
             && ( result.decodedSizeInBytes > *expectedDecodedSize
                  || ( !( result.stoppedPreemptively && stoppedBeforeEof )
                       && ( result.decodedSizeInBytes != *expectedDecodedSize ) ) ) ) {
            std::stringstream message;
            message << "Decoded chunk size does not match the requested decoded size!\n"
                    << "  Block offset          : " << formatBits( blockOffset ) << "\n"
                    << "  Decoded size          : " << result.decodedSizeInBytes << " B\n"
                    << "  Expected decoded size : " << *expectedDecodedSize << " B\n";
            throw std::runtime_error( std::move( message ).str() );
        }

        return result;
    }

public:
    /**
     * This is a static method with mostly non-ref/pointer arguments in order to be thread-safe!
     *
     * @param untilOffset Decode to excluding at least this compressed offset. It can be the offset of the next
     *                    deflate block or next gzip stream but it can also be the starting guess for the block finder
     *                    to find the next deflate block or gzip stream.
     * @param initialWindow Required to resume decoding. Can be empty if, e.g., the blockOffset is at the gzip stream
     *                      start.
     */
    [[nodiscard]] static ChunkData
    decodeBlock( UniqueFileReader &&                                        sharedFileReader,
                 const uint64_t                                             blockOffset,
                 const uint64_t                                             untilOffset,
                 SharedWindow                                               initialWindow,
                 const std::optional<size_t>                                decodedSize,
                 const std::atomic<bool>&                                   cancelThreads,
                 const ChunkConfiguration                                   chunkDataConfiguration,
                 const bool                                                 untilOffsetIsExact = false,
                 const std::function<SharedDecompressedWindow( uint64_t )>& periodicWindowGetter = {} )
    {
        switch ( chunkDataConfiguration.fileType )
        {
        case FileType::BZIP2:
            return Bzip2Chunk<ChunkData>::decodeChunk(
                std::move( sharedFileReader ), blockOffset, untilOffset, cancelThreads, chunkDataConfiguration );
        case FileType::NONE:
            /* Might also throw on this one, but would need to check first whether this may happen for valid data. */
        case FileType::BGZF:
        case FileType::GZIP:
        case FileType::ZLIB:
        case FileType::DEFLATE:
            return GzipChunk<ChunkData>::decodeChunk(
                std::move( sharedFileReader ), blockOffset, untilOffset, std::move( initialWindow ),
                decodedSize, cancelThreads, chunkDataConfiguration, untilOffsetIsExact, periodicWindowGetter );
        }
        throw std::invalid_argument( "Unknown chunk file type!" );
    }

private:
    mutable Statistics m_statistics;

    std::atomic<bool> m_cancelThreads{ false };

    /* Variables required by decodeBlock and which therefore should be either const or locked. */
    const UniqueSharedFileReader m_sharedFileReader;
    std::shared_ptr<BlockFinder> const m_blockFinder;
    std::shared_ptr<BlockMap> const m_blockMap;
    std::shared_ptr<WindowMap> const m_windowMap;

    const bool m_isBgzfFile;

    mutable std::mutex m_chunkConfigurationMutex;
    ChunkConfiguration m_chunkConfiguration;

    /* This is the highest found block inside BlockFinder we ever processed and put into the BlockMap.
     * After the BlockMap has been finalized, this isn't needed anymore. */
    size_t m_nextUnprocessedBlockIndex{ 0 };

    CompressionRatioTracker m_ratioTracker;

    bool m_adaptiveChunkSizing{ false };

    /* This is necessary when blocks have been split in order to find and reuse cached unsplit chunks. */
    std::unordered_map</* block offset */ uint64_t, /* block offset of unsplit "parent" chunk */ uint64_t>
    m_unsplitBlocks;

    PostProcessingFutures m_markersBeingReplaced;

    std::list<ProcessChunk> m_indexFirstSeenChunkCallbacks;
};
}  // namespace rapidgzip
