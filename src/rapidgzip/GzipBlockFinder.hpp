#pragma once

#include <algorithm>
#include <cassert>
#include <climits>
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
#include "PartitionGuessSchedule.hpp"


namespace rapidgzip
{
/**
 * This is a much more lean version of core/BlockFinder. It does not do any actual work aside from finding the first
 * deflate block. Instead, it is mostly doing bookkeeping and simple partitioning using @ref m_spacingInBits to generate
 * guesses beyond the known block offsets and inside the file range.
 *
 * Block offsets can be confirmed, in which case those will be returned. This is important for performant
 * prefetching and is hard to let the BlockMap do.
 *
 * Emitted guesses are append-only and keep their index when offsets are confirmed. Changing the spacing therefore
 * only affects offsets that have not been handed out yet, and a schedule change does not discard in-flight
 * prefetches. Confirmed offsets remain the authoritative source for block indexes.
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
        m_fileSizeInBits( optional::transform( m_file ? m_file->size() : std::nullopt,
                                               [] ( auto size ) { return size * BYTE_SIZE; } ) ),
        m_spacingInBits( spacing * BYTE_SIZE )
    {
        if ( m_spacingInBits < 32_Ki ) {
            /* Well, actually, it could make sense because this is about the spacing in the compressed data but
             * then even more! A spacing of 32 KiB in uncompressed data can lead to index sizes up to the
             * decompressed file. A spacing of 32 KiB in the compressed data can only lead to an index equal that
             * of the compressed file, so it behaves much more reasonable! */
            throw std::invalid_argument( "A spacing smaller than the window size makes no sense!" );
        }

        Error gzipHeaderError = Error::NONE;
        const auto detectedFormat = determineFileTypeAndOffset( m_file, &gzipHeaderError );
        if ( !detectedFormat ) {
            throw std::invalid_argument( formatFileTypeDetectionError( gzipHeaderError ) );
        }

        m_fileType = detectedFormat->first;
        if ( m_fileType == FileType::BGZF ) {
            m_bgzfBlockFinder = std::make_unique<blockfinder::Bgzf>( m_file->clone() );
        }

        m_blockOffsets.push_back( detectedFormat->second );
        m_guessSchedule = PartitionGuessSchedule( detectedFormat->second, m_spacingInBits );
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
        m_guessSchedule.truncateFuture();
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
        return m_fileType;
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
     *         be returned based on the current spacing.
     * @todo ADD TESTS FOR THIS
     */
    [[nodiscard]] std::pair<std::optional<uint64_t>, GetReturnCode>
    get( size_t                  blockIndex,
         [[maybe_unused]] double timeoutInSeconds ) override
    {
        const std::scoped_lock lock( m_mutex );

        if ( m_fileType == FileType::BGZF ) {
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
            return size ? std::make_pair( std::optional<uint64_t>( *size ), GetReturnCode::FAILURE )
                        : std::make_pair( std::optional<uint64_t>{}, GetReturnCode::FAILURE );
        }
        const auto offset = m_guessSchedule.get( blockIndex - m_blockOffsets.size(),
                                                 m_blockOffsets.back(),
                                                 size );
        if ( !offset ) {
            return size ? std::make_pair( std::optional<uint64_t>( *size ), GetReturnCode::FAILURE )
                        : std::make_pair( std::optional<uint64_t>{}, GetReturnCode::FAILURE );
        }
        if ( size && ( *offset >= *size ) ) {
            return { *size, GetReturnCode::FAILURE };
        }
        return { *offset, GetReturnCode::SUCCESS };
    }

    /**
     * @return Index for the block at the requested offset.
     */
    [[nodiscard]] size_t
    find( uint64_t encodedBlockOffsetInBits ) const override
    {
        const std::scoped_lock lock( m_mutex );

        /* Find in sorted vector by bisection. */
        const auto match = std::lower_bound( m_blockOffsets.begin(), m_blockOffsets.end(), encodedBlockOffsetInBits );
        if ( ( match != m_blockOffsets.end() ) && ( *match == encodedBlockOffsetInBits ) ) {
            return std::distance( m_blockOffsets.begin(), match );
        }

        if ( m_blockOffsets.empty() ) {
            throw std::out_of_range( "No blocks were found for the requested offset "
                                     + std::to_string( encodedBlockOffsetInBits ) + "!" );
        }

        if ( encodedBlockOffsetInBits < m_blockOffsets.front() ) {
            throw std::out_of_range( "No block with the specified offset "
                                     + std::to_string( encodedBlockOffsetInBits ) + " exists!" );
        }

        if ( encodedBlockOffsetInBits <= m_blockOffsets.back() ) {
            const auto upper = std::upper_bound( m_blockOffsets.begin(), m_blockOffsets.end(),
                                                 encodedBlockOffsetInBits );
            return static_cast<size_t>( std::distance( m_blockOffsets.begin(), std::prev( upper ) ) );
        }

        /* Offset inside the range of a guessed chunk. */
        if ( const auto partition = m_guessSchedule.findPartition( encodedBlockOffsetInBits,
                                                                   m_blockOffsets.back() );
             partition.has_value() )
        {
            return m_blockOffsets.size()
                   + ( *partition - m_guessSchedule.nextPlannedIndex() );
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
        /* Imported offsets are exact. Use them as the partition list so that lookups map to the confirmed
         * block starts instead of stale guesses from before the index was loaded. */
        m_guessSchedule.reset( blockOffsets );
    }

    [[nodiscard]] uint64_t
    partitionOffsetContainingOffset( uint64_t blockOffset ) const
    {
        const std::scoped_lock lock( m_mutex );

        /* BGZF offsets are exact and there are no guessed partitions. Use the confirmed chunk start as the
         * cache key so that every BGZF chunk is fetched from its own cache entry. */
        if ( ( m_fileType == FileType::BGZF ) && !m_blockOffsets.empty()
             && ( blockOffset >= m_blockOffsets.front() ) && ( blockOffset <= m_blockOffsets.back() ) )
        {
            const auto upper = std::upper_bound( m_blockOffsets.begin(), m_blockOffsets.end(), blockOffset );
            return *std::prev( upper );
        }

        return m_guessSchedule.partitionContaining( blockOffset );
    }

    /** The default spacing used for the first guesses and as upper bound for adaptive schedules. */
    [[nodiscard]] constexpr uint64_t
    spacingInBits() const noexcept
    {
        return m_spacingInBits;
    }

    /** The spacing used for guesses that have not been generated yet. */
    [[nodiscard]] uint64_t
    currentSpacingInBits() const
    {
        const std::scoped_lock lock( m_mutex );
        return m_guessSchedule.currentSpacingInBits();
    }

    /**
     * Change the spacing used for guesses that have not been generated yet. Already generated guesses and
     * confirmed block offsets are not affected. This makes it safe to call while prefetches are in flight.
     */
    void
    setSpacingInBits( uint64_t spacingInBits )
    {
        const std::scoped_lock lock( m_mutex );
        m_guessSchedule.setSpacingInBits( spacingInBits );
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
        if ( ( match != m_blockOffsets.end() ) && ( *match == blockOffset ) ) {
            return true;
        }
        if ( m_finalized ) {
            throw std::invalid_argument( "Already finalized, may not insert further block offsets!" );
        }

        m_blockOffsets.insert( match, blockOffset );
        assert( std::is_sorted( m_blockOffsets.begin(), m_blockOffsets.end() ) );
        m_guessSchedule.confirm( m_blockOffsets.back() );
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
    bool m_finalized{ false };
    const uint64_t m_spacingInBits;

    /**
     * These should only contain confirmed block offsets in order. Use a deque to avoid having to move all
     * subsequent elements when inserting into the sorted container.
     */
    std::deque<uint64_t> m_blockOffsets;

    /** Emitted guesses and the spacing for future guesses. */
    PartitionGuessSchedule m_guessSchedule;

    /** Only used for Bgzf files in which case it will gather offsets in chunks of this. */
    FileType m_fileType{ FileType::NONE };
    std::unique_ptr<blockfinder::Bgzf> m_bgzfBlockFinder;
    const size_t m_batchFetchCount = std::max<size_t>( 16, 3ULL * std::thread::hardware_concurrency() );
};
}  // namespace rapidgzip
