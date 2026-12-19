#pragma once

#include <algorithm>
#include <cassert>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include <core/BlockFinderInterface.hpp>
#include <core/common.hpp>
#include <indexed_bzip2/bzip2.hpp>

#include "blockfinder/Bgzf.hpp"
#include "gzip/deflate.hpp"
#include "gzip/format.hpp"
#include "AdaptiveChunkSchedule.hpp"


namespace rapidgzip
{
/**
 * This is a much more lean version of core/BlockFinder. It does not do any actual work aside from finding the first
 * deflate block. Instead, it is mostly doing bookkeeping and simple partitioning using @ref m_spacingInBits to generate
 * guesses beyond the known block offsets and inside the file range.
 *
 * Block offsets can be confirmed, in which case those will be returned. This is important for performant
 * prefetching and is hard to let the BlockMap do.
 * However, care has to be taken in its usage because block confirmation effectively invalidates block
 * previous indexes!
 */
class GzipBlockFinder final :
    public BlockFinderInterface
{
public:
    using BlockOffsets = std::vector<uint64_t>;

public:
    explicit
    GzipBlockFinder( UniqueFileReader fileReader,
                     uint64_t         spacing ) :
        m_file( std::move( fileReader ) ),
        m_fileSizeInBits( ( m_file ? m_file->size() : std::optional<uintmax_t>{} ).transform(
                              [] ( const auto size ) { return static_cast<uint64_t>( size ) * BYTE_SIZE; } ) ),
        /* The spacing is in the compressed stream, so it is hard to gauge the minimum size that makes sense.
         * Furthermore, this is also used for bzip2. But even the compressed block size has a minimum size for
         * magic bits, so anything smaller than 4 (for deflate Fixed Huffman blocks), or 48 bzip2 magic bits
         * makes no sense at all. For this helper, it is only important to have a non-zero positive spacing. */
        m_spacingInBits( std::max( uint64_t( 1_Ki ), spacing ) * BYTE_SIZE )
    {
        if ( fileType() == FileType::BGZF ) {
            m_bgzfBlockFinder = std::make_unique<blockfinder::Bgzf>( m_file->clone() );
        }

        m_blockOffsets.push_back( /* header end is the first block offset */ m_detectedFileTypeAndHeaderEnd.second );
    }

    /**
     * @return number of block offsets. This number may increase as long as it is not finalized yet.
     */
    [[nodiscard]] size_t
    size() const override
    {
        const std::scoped_lock lock( m_mutex );
        return m_blockOffsets.size();
    }

    void
    finalize()
    {
        const std::scoped_lock lock( m_mutex );
        m_finalized = true;
    }

    [[nodiscard]] bool
    finalized() const override
    {
        const std::scoped_lock lock( m_mutex );
        return m_finalized;
    }

    [[nodiscard]] FileType
    fileType() const noexcept
    {
        return m_detectedFileTypeAndHeaderEnd.first;
    }

    /**
     * Feed the confirmed block offsets to the adaptive schedule.
     * @param verbose Print the new spacing and ratio when the spacing changes.
     * @return Whether the spacing changed.
     */
    [[nodiscard]] bool
    updateChunkSchedule( const BlockMap& blockMap,
                         uint64_t        maxDecodedChunkSize,
                         bool            verbose = false )
    {
        const std::scoped_lock lock( m_mutex );
        return m_chunkSchedule.update( blockMap, maxDecodedChunkSize, verbose );
    }

    /**
     * Insert a known to be exact block offset. They should in general be inserted in sequence because no
     * partitioning will be done before the largest inserted block offset.
     */
    void
    insert( uint64_t blockOffset )
    {
        const std::scoped_lock lock( m_mutex );
        insertUnsafe( blockOffset );
    }

    using BlockFinderInterface::get;

    /**
     * @return The block offset to the given block index or nothing when the block finder is finalized and the
     *         requested block out of range. When the requested block index is not a known one, a guess will
     *         be returned based on @ref m_spacingInBits.
     * @todo ADD TESTS FOR THIS
     */
    [[nodiscard]] std::pair<std::optional<uint64_t>, GetReturnCode>
    get( size_t                  blockIndex,
         [[maybe_unused]] double timeoutInSeconds ) override
    {
        const std::scoped_lock lock( m_mutex );

        if ( fileType() == FileType::BGZF ) {
            return getBgzfBlock( blockIndex );
        }

        if ( blockIndex < m_blockOffsets.size() ) {
            return { m_blockOffsets[blockIndex], GetReturnCode::SUCCESS };
        }

        if ( m_blockOffsets.empty() ) {
            return { std::nullopt, GetReturnCode::FAILURE };
        }
        const auto size = fileSize();
        if ( m_finalized ) {
            return { size, GetReturnCode::FAILURE };
        }
        const auto blockOffset = m_chunkSchedule.get( blockIndex - m_blockOffsets.size(), m_blockOffsets.back(), size );
        if ( !blockOffset ) {
            /* Return the file size as offset for all indexes past the file.
             * This avoids:
             *  - the BlockFetcher waiting until this index becomes "available"
             *  - the previous index offset not being used because there is no untilOffset for it */
            return { size, GetReturnCode::FAILURE };
        }
        if ( size && ( *blockOffset >= *size ) ) {
            return { *size, GetReturnCode::FAILURE };
        }
        return { blockOffset, GetReturnCode::SUCCESS };
    }

    /**
     * @return Index for the block at the requested offset.
     */
    [[nodiscard]] size_t
    find( uint64_t encodedBlockOffsetInBits ) const override
    {
        const std::scoped_lock lock( m_mutex );

        if ( m_blockOffsets.empty() ) {
            throw std::out_of_range( "No blocks were found for the requested offset "
                                     + std::to_string( encodedBlockOffsetInBits ) + "!" );
        }

        if ( encodedBlockOffsetInBits < m_blockOffsets.front() ) {
            throw std::out_of_range( "No block with the specified offset "
                                     + std::to_string( encodedBlockOffsetInBits ) + " exists!" );
        }

        if ( encodedBlockOffsetInBits <= m_blockOffsets.back() ) {
            /* Find the last confirmed block at or before the requested offset by bisection. */
            const auto upper = std::upper_bound( m_blockOffsets.begin(), m_blockOffsets.end(),
                                                 encodedBlockOffsetInBits );
            return static_cast<size_t>( std::distance( m_blockOffsets.begin(), std::prev( upper ) ) );
        }

        /* Offset inside the range of a guessed chunk. */
        if ( const auto relativeIndex = m_chunkSchedule.find( encodedBlockOffsetInBits, m_blockOffsets.back() );
             relativeIndex.has_value() )
        {
            return m_blockOffsets.size() + *relativeIndex;
        }

        /* Between the last confirmed block and the first unconfirmed guess. */
        return m_blockOffsets.size() - 1;
    }

    void
    setBlockOffsets( const std::vector<uint64_t>& blockOffsets )
    {
        /* An empty list is valid for an empty archive. get() returns FAILURE and find() throws a clear
         * out_of_range, so no caller dereferences the empty vector. */
        /* Replace all state under the same lock that get(), find(), and size() use. Calling finalize() here
         * would take the non-recursive mutex a second time. */
        const std::scoped_lock lock( m_mutex );
        m_blockOffsets.assign( blockOffsets.begin(), blockOffsets.end() );
        m_finalized = true;
    }

    [[nodiscard]] uint64_t
    partitionOffsetContainingOffset( uint64_t blockOffset ) const
    {
        const std::scoped_lock lock( m_mutex );
        return m_chunkSchedule.partitionContaining( blockOffset );
    }

private:
    [[nodiscard]] std::optional<uint64_t>
    fileSize()
    {
        if ( m_fileSizeInBits ) {
            return m_fileSizeInBits;
        }

        const auto fileSize = m_file->size();
        if ( fileSize ) {
            m_fileSizeInBits = *fileSize * CHAR_BIT;
            return m_fileSizeInBits;
        }

        return std::nullopt;
    }

    bool
    insertUnsafe( uint64_t blockOffset )
    {
        const auto size = fileSize();
        if ( size.has_value() && ( blockOffset >= *size ) ) {
            return false;
        }

        const auto match = std::lower_bound( m_blockOffsets.begin(), m_blockOffsets.end(), blockOffset );
        if ( ( match == m_blockOffsets.end() ) || ( *match != blockOffset ) ) {
            if ( m_finalized ) {
                throw std::invalid_argument( "Already finalized, may not insert further block offsets!" );
            }
            m_blockOffsets.insert( match, blockOffset );
            assert( std::is_sorted( m_blockOffsets.begin(), m_blockOffsets.end() ) );
        }

        return true;
    }

    void
    gatherMoreBgzfBlocks( size_t blockIndex )
    {
        while ( blockIndex + m_batchFetchCount >= m_blockOffsets.size() ) {
            const auto nextOffset = m_bgzfBlockFinder->find();
            if ( !nextOffset ) {
                break;
            }
            if ( *nextOffset < m_blockOffsets.back() + m_spacingInBits ) {
                continue;
            }
            if ( !insertUnsafe( *nextOffset ) ) {
                break;
            }
        }
    }

    [[nodiscard]] std::pair<std::optional<uint64_t>, GetReturnCode>
    getBgzfBlock( size_t blockIndex )
    {
        if ( m_bgzfBlockFinder && !m_finalized ) {
            gatherMoreBgzfBlocks( blockIndex );
        }

        if ( blockIndex < m_blockOffsets.size() ) {
            return { m_blockOffsets[blockIndex], GetReturnCode::SUCCESS };
        }

        if ( const auto size = fileSize() ) {
            return { *size, GetReturnCode::FAILURE };
        }
        return { std::nullopt, GetReturnCode::FAILURE };
    }

private:
    mutable std::mutex m_mutex;

    const UniqueFileReader m_file;
    std::optional<uint64_t> m_fileSizeInBits;
    std::atomic<bool> m_finalized{ false };
    const uint64_t m_spacingInBits;

    /** Detected early because the adaptive schedule needs the file type during construction. */
    const std::pair<FileType, /* offset */ size_t> m_detectedFileTypeAndHeaderEnd =
        [] ( const auto& file )
        {
            auto gzipHeaderError = Error::NONE;
            const auto detectedFormat = determineFileTypeAndOffset( file, &gzipHeaderError );
            if ( !detectedFormat ) {
                throw std::invalid_argument( formatFileTypeDetectionError( gzipHeaderError ) );
            }
            return *detectedFormat;
        } ( m_file );

    AdaptiveChunkSchedule m_chunkSchedule{ m_spacingInBits, m_detectedFileTypeAndHeaderEnd.first };

    /**
     * These should only contain confirmed block offsets in order. Use a deque to avoid having to move all
     * subsequent elements when inserting into the sorted container.
     */
    std::deque<uint64_t> m_blockOffsets;

    /** Only used for Bgzf files in which case it will gather offsets in chunks of this. */
    std::unique_ptr<blockfinder::Bgzf> m_bgzfBlockFinder;
    const size_t m_batchFetchCount = std::max<size_t>( 16, 3ULL * std::thread::hardware_concurrency() );
};
}  // namespace rapidgzip
