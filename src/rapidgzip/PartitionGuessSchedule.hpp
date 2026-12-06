#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>


namespace rapidgzip
{
/**
 * Generates guessed block offsets on a fixed-size grid after the last confirmed block offset.
 *
 * The grid is defined by the spacing in bits. The first guess is the first grid multiple after the last
 * confirmed offset. This keeps the guess logic separate from GzipBlockFinder's confirmed-offset bookkeeping
 * and file-type handling.
 */
class PartitionGuessSchedule
{
public:
    explicit
    PartitionGuessSchedule( uint64_t spacingInBits ) :
        m_spacingInBits( spacingInBits )
    {}

    [[nodiscard]] uint64_t
    spacingInBits() const noexcept
    {
        return m_spacingInBits;
    }

    /**
     * @param blockIndex The requested block index. Must be at least @p confirmedCount.
     * @param confirmedCount Number of confirmed block offsets.
     * @param lastConfirmedOffsetInBits The largest confirmed block offset.
     * @param fileSizeInBits If known, no guess at or beyond the file size is returned.
     * @return The guessed offset for the requested index, or nothing if it is out of range.
     */
    [[nodiscard]] std::optional<uint64_t>
    get( size_t                  blockIndex,
         size_t                  confirmedCount,
         uint64_t                lastConfirmedOffsetInBits,
         std::optional<uint64_t> fileSizeInBits ) const
    {
        if ( ( m_spacingInBits == 0 ) || ( blockIndex < confirmedCount ) ) {
            return std::nullopt;
        }

        const auto first = firstPartitionIndex( lastConfirmedOffsetInBits );
        const auto blockIndexOutside = static_cast<uint64_t>( blockIndex - confirmedCount );
        if ( blockIndexOutside > std::numeric_limits<uint64_t>::max() - first ) {
            return std::nullopt;
        }
        const auto partitionIndex = first + blockIndexOutside;
        if ( partitionIndex > std::numeric_limits<uint64_t>::max() / m_spacingInBits ) {
            return std::nullopt;
        }

        const auto blockOffset = partitionIndex * m_spacingInBits;
        if ( fileSizeInBits.has_value() && ( blockOffset >= *fileSizeInBits ) ) {
            return std::nullopt;
        }
        return blockOffset;
    }

    /**
     * @return The block index for a guessed offset, or nothing if the offset is not a valid guess.
     */
    [[nodiscard]] std::optional<size_t>
    find( uint64_t encodedBlockOffsetInBits,
          size_t   confirmedCount,
          uint64_t lastConfirmedOffsetInBits ) const
    {
        if ( ( m_spacingInBits == 0 )
             || ( encodedBlockOffsetInBits <= lastConfirmedOffsetInBits )
             || ( encodedBlockOffsetInBits % m_spacingInBits != 0 ) )
        {
            return std::nullopt;
        }

        const auto partitionIndex = encodedBlockOffsetInBits / m_spacingInBits;
        const auto first = firstPartitionIndex( lastConfirmedOffsetInBits );
        if ( partitionIndex < first ) {
            return std::nullopt;
        }

        const auto indexOutside = partitionIndex - first;
        if ( indexOutside > std::numeric_limits<size_t>::max() - confirmedCount ) {
            return std::nullopt;
        }
        return confirmedCount + static_cast<size_t>( indexOutside );
    }

    /** @return The grid partition containing @p blockOffset. */
    [[nodiscard]] uint64_t
    partitionContaining( uint64_t blockOffset ) const
    {
        if ( m_spacingInBits == 0 ) {
            return blockOffset;
        }
        return ( blockOffset / m_spacingInBits ) * m_spacingInBits;
    }

private:
    [[nodiscard]] uint64_t
    firstPartitionIndex( uint64_t lastConfirmedOffsetInBits ) const noexcept
    {
        return lastConfirmedOffsetInBits / m_spacingInBits + 1;
    }

private:
    uint64_t m_spacingInBits{ 0 };
};
}  // namespace rapidgzip
