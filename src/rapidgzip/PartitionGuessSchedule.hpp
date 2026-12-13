#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

#include <core/common.hpp>


namespace rapidgzip
{
/**
 * Generates guessed block offsets on a fixed-size grid after the last confirmed block offset.
 *
 * The grid is defined by the spacing in bits. The first guess is the first grid multiple after the last
 * confirmed offset.
 */
class PartitionGuessSchedule
{
public:
    /**
     * @param relativeBlockIndex The requested block index. A value of 0 corresponds to the first guessed
     *        schedule offset after @ref lastConfirmedOffsetInBits.
     * @param lastConfirmedOffsetInBits The largest confirmed block offset.
     * @param fileSizeInBits If known, no guess at or beyond the file size is returned.
     * @param spacingInBits The grid spacing. Values below 1 are treated as 1.
     * @return The guessed offset for the requested index, or nothing if it is out of range.
     */
    [[nodiscard]] std::optional<uint64_t>
    get( size_t                  relativeBlockIndex,
         uint64_t                lastConfirmedOffsetInBits,
         std::optional<uint64_t> fileSizeInBits,
         uint64_t                spacingInBits ) const
    {
        const auto spacing = std::max( uint64_t( 1 ), spacingInBits );

        /* We have to convert the @ref blockIndex accounting for the confirmedCount. */
        const auto first = firstPartitionIndex( lastConfirmedOffsetInBits, spacing );
        /* unlikely verbose overflow check */
        if ( UNLIKELY( relativeBlockIndex > std::numeric_limits<uint64_t>::max() - first ) ) [[unlikely]] {
            return std::nullopt;
        }

        const auto partitionIndex = first + relativeBlockIndex;
        /* unlikely verbose overflow check */
        if ( UNLIKELY( partitionIndex > std::numeric_limits<uint64_t>::max() / spacing ) ) [[unlikely]] {
            return std::nullopt;
        }

        const auto blockOffset = partitionIndex * spacing;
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
          uint64_t lastConfirmedOffsetInBits,
          uint64_t spacingInBits ) const
    {
        const auto spacing = std::max( uint64_t( 1 ), spacingInBits );

        /* Reject offsets smaller than the last confirmed because this class is only responsible for the guesses.
         * We can also filter bogus offsets because all we return are expected to be divisible by spacingInBits.
         * This is in contrast to @ref partitionContaining, which allows inexact offsets.
         * Alternatively, we could also correct encodedBlockOffsetInBits with partitionContaining. */
        if ( ( encodedBlockOffsetInBits <= lastConfirmedOffsetInBits )
             || ( encodedBlockOffsetInBits % spacing != 0 ) )
        {
            return std::nullopt;
        }

        /* We have to adjust the pure guess index using the actual confirmed indexes. This way we account
         * for guessed offsets not containing any block, or multiple in case of chunk splitting, etc. */
        const auto partitionIndex = encodedBlockOffsetInBits / spacing;
        const auto first = firstPartitionIndex( lastConfirmedOffsetInBits, spacing );
        if ( partitionIndex < first ) {
            return std::nullopt;
        }

        const auto indexOutside = partitionIndex - first;
        if ( indexOutside > std::numeric_limits<size_t>::max() ) {
            return std::nullopt;
        }
        return static_cast<size_t>( indexOutside );
    }

    /** @return The grid partition offset containing @p blockOffset. */
    [[nodiscard]] uint64_t
    partitionContaining( uint64_t blockOffset,
                         uint64_t spacingInBits ) const
    {
        const auto spacing = std::max( uint64_t( 1 ), spacingInBits );
        /* Round down to the spacing grid. */
        return ( blockOffset / spacing ) * spacing;
    }

private:
    /**
     * @return the "index" corresponding to the first "guessed" block offset given by the formula i * @p spacing
     *         for i in N_0 with the requirement that it must be larger (not equal) than the last confirmed offset.
     */
    [[nodiscard]] uint64_t
    firstPartitionIndex( uint64_t lastConfirmedOffsetInBits,
                         uint64_t spacing ) const noexcept
    {
        /* Consider a spacing of 2. The guesses would return offsets at 0, 2, 4, 6, ...
         * If the last confirmed offset was 0 or 1 , then the next partition offset would be 2, i.e.,
         * we should return the index 1. If the last confirmed offset was 2 or 3, we should return 2 and so on.
         * This means we want to divide by the spacing and round the result down and add plus 1 to that. */
        return lastConfirmedOffsetInBits / spacing + 1;
    }
};
}  // namespace rapidgzip
