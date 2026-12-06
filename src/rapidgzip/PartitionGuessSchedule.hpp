#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>


namespace rapidgzip
{
/**
 * Keeps the partition offsets that have already been handed out as guesses and the spacing used to generate
 * new ones. Already emitted partitions are never changed, so changing the spacing does not invalidate cache
 * keys of in-flight prefetches.
 *
 * The partition list is seeded with the first confirmed block offset and then grows append-only. Confirmed
 * offsets are not inserted into the list. Instead, the cursor @ref m_nextPlannedIndex marks the first emitted
 * partition that is greater than the last confirmed offset. Everything before the cursor is either a confirmed
 * block or an emitted guess that is now contained in a confirmed chunk, and therefore remains a valid cache key.
 */
class PartitionGuessSchedule
{
public:
    PartitionGuessSchedule() = default;

    explicit
    PartitionGuessSchedule( uint64_t initialOffsetInBits,
                            uint64_t spacingInBits ) :
        m_currentSpacingInBits( spacingInBits ),
        m_partitions{ initialOffsetInBits },
        m_nextPlannedIndex( 1 )
    {}

    void
    setSpacingInBits( uint64_t spacingInBits ) noexcept
    {
        if ( spacingInBits != 0 ) {
            m_currentSpacingInBits = spacingInBits;
        }
    }

    [[nodiscard]] uint64_t
    currentSpacingInBits() const noexcept
    {
        return m_currentSpacingInBits;
    }

    [[nodiscard]] size_t
    nextPlannedIndex() const noexcept
    {
        return m_nextPlannedIndex;
    }

    /** Move the cursor behind all emitted partitions that are at or before the last confirmed offset. */
    void
    confirm( uint64_t lastConfirmedOffsetInBits ) noexcept
    {
        m_nextPlannedIndex = static_cast<size_t>(
            std::upper_bound( m_partitions.begin(), m_partitions.end(), lastConfirmedOffsetInBits )
            - m_partitions.begin() );
    }

    /**
     * @param unconfirmedIndex Zero-based index among the offsets after the last confirmed one.
     * @param lastConfirmedOffsetInBits The largest confirmed offset. New guesses must be greater than it.
     * @param fileSizeInBits If known, no guess at or beyond the file size is generated.
     * @return The emitted partition for that index, or nothing if it would be out of range.
     */
    [[nodiscard]] std::optional<uint64_t>
    get( size_t                  unconfirmedIndex,
         uint64_t                lastConfirmedOffsetInBits,
         std::optional<uint64_t> fileSizeInBits )
    {
        if ( m_currentSpacingInBits == 0 ) {
            return std::nullopt;
        }
        if ( unconfirmedIndex > std::numeric_limits<size_t>::max() - m_nextPlannedIndex ) {
            return std::nullopt;
        }

        const auto targetIndex = m_nextPlannedIndex + unconfirmedIndex;
        while ( m_partitions.size() <= targetIndex ) {
            if ( m_partitions.empty() ) {
                return std::nullopt;
            }

            const auto baseOffset = std::max( m_partitions.back(), lastConfirmedOffsetInBits );
            const auto partitionIndex = baseOffset / m_currentSpacingInBits;
            if ( partitionIndex >= std::numeric_limits<uint64_t>::max() / m_currentSpacingInBits ) {
                return std::nullopt;
            }

            const auto nextOffset = ( partitionIndex + 1 ) * m_currentSpacingInBits;
            if ( ( fileSizeInBits.has_value() && ( nextOffset >= *fileSizeInBits ) )
                 || ( nextOffset <= baseOffset ) )
            {
                return std::nullopt;
            }
            m_partitions.push_back( nextOffset );
        }

        return m_partitions[targetIndex];
    }

    /**
     * @return The position in the emitted partition list that contains @p offsetInBits, or nothing if
     *         @p offsetInBits is before the first unconfirmed partition. The caller maps this position to a
     *         block index.
     */
    [[nodiscard]] std::optional<size_t>
    findPartition( uint64_t offsetInBits,
                   uint64_t lastConfirmedOffsetInBits ) const
    {
        if ( ( offsetInBits <= lastConfirmedOffsetInBits ) || ( m_nextPlannedIndex >= m_partitions.size() ) ) {
            return std::nullopt;
        }

        const auto begin = m_partitions.begin() + static_cast<std::ptrdiff_t>( m_nextPlannedIndex );
        const auto match = std::lower_bound( begin, m_partitions.end(), offsetInBits );
        if ( match == begin ) {
            return std::nullopt;
        }
        if ( ( match != m_partitions.end() ) && ( *match == offsetInBits ) ) {
            return static_cast<size_t>( match - m_partitions.begin() );
        }
        return static_cast<size_t>( std::prev( match ) - m_partitions.begin() );
    }

    /** @return The greatest emitted or confirmed partition at or before @p offsetInBits. */
    [[nodiscard]] uint64_t
    partitionContaining( uint64_t offsetInBits ) const
    {
        if ( m_partitions.empty() ) {
            return offsetInBits;
        }

        const auto upper = std::upper_bound( m_partitions.begin(), m_partitions.end(), offsetInBits );
        if ( upper == m_partitions.begin() ) {
            return offsetInBits;
        }
        return *std::prev( upper );
    }

    /** Use all confirmed offsets as partitions. Intended for a finalized, precomputed index. */
    void
    reset( const std::vector<uint64_t>& confirmedOffsets )
    {
        m_partitions = confirmedOffsets;
        m_nextPlannedIndex = m_partitions.size();
    }

    /** Drop guesses that were never confirmed, e.g. after finalizing the block finder. */
    void
    truncateFuture() noexcept
    {
        if ( m_nextPlannedIndex < m_partitions.size() ) {
            m_partitions.resize( m_nextPlannedIndex );
        }
    }

private:
    uint64_t m_currentSpacingInBits{ 0 };
    std::vector<uint64_t> m_partitions;
    size_t m_nextPlannedIndex{ 0 };
};
}  // namespace rapidgzip
