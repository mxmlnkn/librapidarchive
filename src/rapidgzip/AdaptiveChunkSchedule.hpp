#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <vector>

#include <core/BlockMap.hpp>
#include <core/common.hpp>

#include "gzip/gzip.hpp"


namespace rapidgzip
{
/**
 * Owns the emitted chunk-start guesses and the spacing used for new guesses.
 *
 * Emitted guesses are append-only so they stay stable cache keys. The spacing only changes for guesses
 * that have not been emitted yet.
 *
 * Offsets fall into three regions:
 *
 *   confirmed block offsets (owned by the block finder), growing as chunks finish:
 *   --o----o----o----o----o----o-- ... -->
 *                              ^
 *                              lastConfirmedOffset
 *
 *   m_emittedGuesses (owned here, sorted and append-only):
 *   [ g g g g g g g g | g g g g g ]  <- future guesses are appended at the end
 *     0               ^
 *                     unconfirmedBeginIndex = first guess after lastConfirmedOffset
 *
 * Guesses up to lastConfirmedOffset are as good as confirmed and stay valid cache partitions. Guesses
 * after it are still speculative. get() and find() index relative to unconfirmedBeginIndex, and new
 * guesses continue after the last emitted guess using currentSpacingInBits.
 */
class AdaptiveChunkSchedule
{
public:
    explicit
    AdaptiveChunkSchedule( uint64_t initialSpacingInBits,
                           FileType fileType = FileType::NONE ) :
        m_currentSpacingInBits( std::max( uint64_t( 1 ), initialSpacingInBits ) ),
        m_defaultSpacingInBits( std::max( uint64_t( 1 ), initialSpacingInBits ) ),
        m_fileType( fileType )
    {}

    /** The spacing used for newly generated guesses. */
    [[nodiscard]] uint64_t
    currentSpacingInBits() const noexcept
    {
        return m_currentSpacingInBits;
    }

    /**
     * Change the spacing used for guesses that have not been generated yet. Already emitted guesses and
     * confirmed offsets are not affected, so this is safe while prefetches are in flight.
     */
    void
    setSpacingInBits( uint64_t spacingInBits ) noexcept
    {
        if ( spacingInBits != 0 ) {
            m_currentSpacingInBits = spacingInBits;
        }
    }

    /**
     * Consume the confirmed block offsets and, when the compression ratio warrants it, choose a smaller
     * spacing for future guesses.
     *
     * The ratio is computed backwards over the last @p maxDecodedChunkSize decoded bytes, starting with
     * the last block, whose size is stored separately because it has no successor offset yet.
     *
     * @param blockMap Reference to the block map with the confirmed offsets.
     * @param maxDecodedChunkSize The hard decoded-size limit. std::numeric_limits<uint64_t>::max() disables
     *        shrinking.
     * @param verbose Print the chosen spacing and ratio when the spacing changes.
     * @return Whether the spacing changed.
     */
    [[nodiscard]] bool
    update( const BlockMap& blockMap,
            uint64_t        maxDecodedChunkSize,
            bool            verbose = false )
    {
        /* Without a decoded-size limit, there is no reason to shrink chunks. */
        if ( maxDecodedChunkSize == std::numeric_limits<uint64_t>::max() ) {
            return false;
        }

        /* Measure the compression ratio over the most recent maxDecodedChunkSize decoded bytes. */
        const auto ratio = [&] () {
            auto view = blockMap.blockToDataOffsets();
            const auto& offsets = view.offsets;
            if ( offsets.empty() ) {
                return 0.0;
            }

            const auto decodedEnd = offsets.back().second + view.lastBlockDecodedSizeInBytes;
            const auto windowBegin = ( decodedEnd > maxDecodedChunkSize )
                                     ? decodedEnd - maxDecodedChunkSize : uint64_t( 0 );

            /* Bisect for the block containing windowBegin, then include it and everything newer. */
            const auto upper = std::upper_bound(
                offsets.begin(), offsets.end(), windowBegin,
                [] ( uint64_t offset, const auto& block ) { return offset < block.second; } );
            const auto first = ( upper == offsets.begin() ) ? upper : std::prev( upper );
            const auto firstIndex = static_cast<size_t>( std::distance( offsets.begin(), first ) );

            uint64_t encodedSizeInBits{ 0 };
            uint64_t decodedSizeInBytes{ 0 };

            if ( ( view.lastBlockEncodedSizeInBits > 0 ) && ( view.lastBlockDecodedSizeInBytes > 0 ) ) {
                encodedSizeInBits += view.lastBlockEncodedSizeInBits;
                decodedSizeInBytes += view.lastBlockDecodedSizeInBytes;
            }

            for ( auto i = firstIndex + 1; i < offsets.size(); ++i ) {
                const auto encodedSize = offsets[i].first - offsets[i - 1].first;
                const auto decodedSize = offsets[i].second - offsets[i - 1].second;
                if ( ( encodedSize == 0 ) || ( decodedSize == 0 ) ) {
                    continue;
                }
                encodedSizeInBits += encodedSize;
                decodedSizeInBytes += decodedSize;
            }

            if ( ( encodedSizeInBits == 0 ) || ( decodedSizeInBytes == 0 ) ) {
                return 0.0;
            }
            return static_cast<double>( decodedSizeInBytes ) * BYTE_SIZE
                   / static_cast<double>( encodedSizeInBits );
        }();

        if ( !( ratio > 0 ) ) {
            return false;
        }

        /* Convert the ratio into the largest spacing that still keeps a future chunk below the limit. */
        const auto defaultSpacingBytes = m_defaultSpacingInBits / BYTE_SIZE;
        const auto targetDecodedBytes =
            static_cast<double>( maxDecodedChunkSize )
            * ( ( ratio * static_cast<double>( defaultSpacingBytes ) >= static_cast<double>( maxDecodedChunkSize ) )
                ? 0.5 : 3.0 / 4.0 );

        /* Very small chunks have too much per-chunk overhead. The encoded chunk size, not the decoded
         * one, determines the block finder and prefetch overhead. BZIP2 finds blocks much faster, so it
         * can profit from a smaller floor. */
        const auto minimumSpacingBytes = std::min( defaultSpacingBytes,
                                                   m_fileType == FileType::BZIP2 ? 32_Ki : 256_Ki );

        auto targetSpacingBytes = defaultSpacingBytes;
        for ( const auto idealSpacingBytes = targetDecodedBytes / ratio;
              ( static_cast<double>( targetSpacingBytes ) > idealSpacingBytes )
              && ( targetSpacingBytes / 2 >= minimumSpacingBytes );
              targetSpacingBytes /= 2 )
        {}

        /* A single noisy window is not sufficient evidence to grow the spacing. For now, only shrink.
         * Growing again would need hysteresis, e.g., several consecutive low-ratio windows. */
        const auto targetSpacingInBits =
            std::min( targetSpacingBytes, m_currentSpacingInBits / BYTE_SIZE ) * BYTE_SIZE;
        if ( targetSpacingInBits == m_currentSpacingInBits ) {
            return false;
        }

        if ( verbose ) {
            std::cerr << "[AdaptiveChunkSchedule] " << m_defaultSpacingInBits / BYTE_SIZE / 1024
                      << " KiB default -> " << targetSpacingInBits / BYTE_SIZE / 1024
                      << " KiB compressed (decoded target " << targetDecodedBytes / 1024
                      << " KiB, ratio " << ratio << ")\n";
        }

        m_currentSpacingInBits = targetSpacingInBits;
        return true;
    }

    /**
     * @param relativeBlockIndex Index into the unconfirmed guesses. 0 is the first guess after the last
     *        confirmed offset.
     * @return The emitted guess for that index, generating and remembering it if necessary.
     */
    [[nodiscard]] std::optional<uint64_t>
    get( size_t                  relativeBlockIndex,
         uint64_t                lastConfirmedOffsetInBits,
         std::optional<uint64_t> fileSizeInBits )
    {
        const auto firstUnconfirmedIndex = unconfirmedBeginIndex( lastConfirmedOffsetInBits );
        if ( relativeBlockIndex > std::numeric_limits<size_t>::max() - firstUnconfirmedIndex ) {
            return std::nullopt;
        }

        const auto targetIndex = firstUnconfirmedIndex + relativeBlockIndex;
        while ( m_emittedGuesses.size() <= targetIndex ) {
            const auto baseOffset =
                std::max( m_emittedGuesses.empty() ? lastConfirmedOffsetInBits : m_emittedGuesses.back(),
                          lastConfirmedOffsetInBits );
            const auto spacing = std::max( uint64_t( 1 ), m_currentSpacingInBits );
            const auto nextIndex = checkedAddition( baseOffset / spacing, uint64_t( 1 ) );
            const auto nextOffset = nextIndex ? checkedMultiply( *nextIndex, spacing ) : std::nullopt;
            if ( !nextOffset
                 || ( *nextOffset <= baseOffset )
                 || ( fileSizeInBits && ( *nextOffset >= *fileSizeInBits ) ) )
            {
                return std::nullopt;
            }
            m_emittedGuesses.push_back( *nextOffset );
        }

        return m_emittedGuesses[targetIndex];
    }

    /**
     * @return Index relative to the first unconfirmed guess for the emitted guess whose partition contains
     *         @p encodedBlockOffsetInBits, or nothing if it is already confirmed.
     */
    [[nodiscard]] std::optional<size_t>
    find( uint64_t encodedBlockOffsetInBits,
          uint64_t lastConfirmedOffsetInBits ) const
    {
        const auto beginIndex = unconfirmedBeginIndex( lastConfirmedOffsetInBits );
        if ( ( encodedBlockOffsetInBits <= lastConfirmedOffsetInBits )
             || ( beginIndex >= m_emittedGuesses.size() ) )
        {
            return std::nullopt;
        }

        const auto begin = m_emittedGuesses.begin() + static_cast<std::ptrdiff_t>( beginIndex );
        const auto match = std::upper_bound( begin, m_emittedGuesses.end(), encodedBlockOffsetInBits );
        if ( match == begin ) {
            return std::nullopt;
        }
        return static_cast<size_t>( std::distance( begin, std::prev( match ) ) );
    }

    /**
     * @return The greatest emitted guess at or before @p blockOffset, or @p blockOffset itself when there is
     *         none. This is the stable cache key for a chunk.
     */
    [[nodiscard]] uint64_t
    partitionContaining( uint64_t blockOffset ) const
    {
        if ( m_emittedGuesses.empty() ) {
            return blockOffset;
        }

        const auto upper = std::upper_bound( m_emittedGuesses.begin(), m_emittedGuesses.end(), blockOffset );
        if ( upper == m_emittedGuesses.begin() ) {
            return blockOffset;
        }
        return *std::prev( upper );
    }

private:
    /**
     * The first emitted guess after the confirmed offsets. Confirmed offsets are tracked by the block finder.
     * This schedule only needs to derive which already-emitted guesses are still speculative.
     */
    [[nodiscard]] size_t
    unconfirmedBeginIndex( uint64_t lastConfirmedOffsetInBits ) const
    {
        return static_cast<size_t>(
            std::upper_bound( m_emittedGuesses.begin(), m_emittedGuesses.end(), lastConfirmedOffsetInBits )
            - m_emittedGuesses.begin() );
    }

private:
    uint64_t m_currentSpacingInBits{ 1 };
    const uint64_t m_defaultSpacingInBits{ 1 };
    const FileType m_fileType{ FileType::NONE };
    std::vector<uint64_t> m_emittedGuesses;
};
}  // namespace rapidgzip
