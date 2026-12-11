#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <vector>

#include <core/common.hpp>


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
    AdaptiveChunkSchedule( uint64_t initialSpacingInBits ) :
        m_currentSpacingInBits( std::max( uint64_t( 1 ), initialSpacingInBits ) )
    {}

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
    std::vector<uint64_t> m_emittedGuesses;
};
}  // namespace rapidgzip
