#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <numeric>
#include <type_traits>
#include <utility>
#include <vector>

#include <core/common.hpp>
#include <core/FasterVector.hpp>
#include <core/VectorView.hpp>

#include "CompressedVector.hpp"
#include "DecodedDataView.hpp"
#include "gzip/definitions.hpp"
#include "MarkerReplacement.hpp"

#ifdef RAPIDGZIP_PACKED_MARKERS
    #include "PackedMarkerData.hpp"
#endif


namespace rapidgzip::deflate
{
using MarkerVector = FasterVector<uint16_t>;
using DecodedVector = FasterVector<uint8_t>;


struct AppendStatistics
{
    double allocationDuration{ 0 };
    double copyDuration{ 0 };
    double markerAppendDuration{ 0 };
};


struct DecodedData
{
public:
    using WindowView = VectorView<uint8_t>;

    class Iterator
    {
    public:
        /**
         * This iterator provides a view of the decoded data as requested via an offset and a length.
         * If no relative offset or length is specified it will create a view of all of the data.
         * The interface will return subviews as pointer-length pairs because the data might not be
         * in one contiguous chunk internally.
         */
        explicit
        Iterator( const DecodedData& decodedData,
                  const size_t       offsetInChunk = 0,
                  const size_t       size = std::numeric_limits<size_t>::max() ) :
            m_data( decodedData ),
            m_size( size ),
            m_offsetInChunk( offsetInChunk )
        {
            /* Iterate over the chunks and decrease m_offsetInChunk by each chunk size until it validly points
             * into m_currentChunk, i.e., is smaller than its size. */
            for ( m_currentChunk = 0; m_currentChunk < m_data.data.size(); ++m_currentChunk ) {
                const auto& chunk = m_data.data[m_currentChunk];
                if ( ( m_offsetInChunk < chunk.size() ) && !chunk.empty() ) {
                    m_sizeInChunk = std::min( chunk.size() - m_offsetInChunk, m_size );
                    break;
                }
                m_offsetInChunk -= chunk.size();
            }
        }

        [[nodiscard]] operator bool() const noexcept
        {
            return ( m_currentChunk < m_data.data.size() ) && ( m_processedSize < m_size );
        }

        [[nodiscard]] std::pair<const void*, size_t>
        operator*() const
        {
            const auto& chunk = m_data.data[m_currentChunk];
            return { chunk.data() + m_offsetInChunk, m_sizeInChunk };
        }

        void
        operator++()
        {
            m_processedSize += m_sizeInChunk;
            m_offsetInChunk = 0;
            m_sizeInChunk = 0;

            if ( m_processedSize > m_size ) {
                throw std::logic_error( "Iterated over more bytes than was requested!" );
            }

            if ( !static_cast<bool>( *this ) ) {
                return;
            }

            ++m_currentChunk;
            for ( ; m_currentChunk < m_data.data.size(); ++m_currentChunk ) {
                const auto& chunk = m_data.data[m_currentChunk];
                if ( !chunk.empty() ) {
                    m_sizeInChunk = std::min( chunk.size(), m_size - m_processedSize );
                    break;
                }
            }
        }

    private:
        const DecodedData& m_data;
        const size_t m_size;

        size_t m_currentChunk{ 0 };
        size_t m_offsetInChunk{ 0 };
        size_t m_sizeInChunk{ 0 };
        size_t m_processedSize{ 0 };
    };

public:
    AppendStatistics
    append( DecodedVector&& toAppend )
    {
        AppendStatistics result;
        if ( !toAppend.empty() ) {
            const auto t0 = now();
            dataBuffers.emplace_back( std::move( toAppend ) );
            dataBuffers.back().shrink_to_fit();
            data.emplace_back( dataBuffers.back().data(), dataBuffers.back().size() );
            result.allocationDuration = duration( t0 );
        }
        return result;
    }

    AppendStatistics
    append( DecodedDataView const& buffers );

    [[nodiscard]] size_t
    dataSize() const noexcept
    {
        const auto addSize = [] ( const size_t size, const auto& container ) { return size + container.size(); };
        return std::accumulate( data.begin(), data.end(), size_t( 0 ), addSize );
    }

    [[nodiscard]] size_t
    dataWithMarkersSize() const noexcept
    {
    #ifdef RAPIDGZIP_PACKED_MARKERS
        size_t result = 0;
        for ( const auto& chunk : dataWithMarkers ) {
            result += chunk.size();
        }
        return result;
    #else
        const auto addSize = [] ( const size_t size, const auto& container ) { return size + container.size(); };
        return std::accumulate( dataWithMarkers.begin(), dataWithMarkers.end(), size_t( 0 ), addSize );
    #endif
    }

    [[nodiscard]] size_t
    size() const noexcept
    {
        return dataSize() + dataWithMarkersSize();
    }

    [[nodiscard]] size_t
    sizeInBytes() const noexcept
    {
    #ifdef RAPIDGZIP_PACKED_MARKERS
        size_t result = dataSize();
        for ( const auto& chunk : dataWithMarkers ) {
            result += chunk.sizeInBytes();
        }
        return result;
    #else
        return dataSize() * sizeof( uint8_t ) + dataWithMarkersSize() * sizeof( uint16_t );
    #endif
    }

    /**
     * This is used to determine whether it is necessary to call applyWindow.
     * Testing for @ref dataWithMarkers.empty() is not sufficient because markers could be contained
     * in other members for derived classes! In that case @ref containsMarkers will be overridden.
     * @note Probably should not be called internally because it is allowed to be shadowed by a child class method.
     */
    [[nodiscard]] bool
    containsMarkers() const noexcept
    {
    #ifdef RAPIDGZIP_PACKED_MARKERS
        for ( const auto& chunk : dataWithMarkers ) {
            if ( chunk.hasMarkers() ) {
                return true;
            }
        }
        return false;
    #else
        return !dataWithMarkers.empty();
    #endif
    }

    [[nodiscard]] size_t
    countMarkerSymbols() const;

    /**
     * Replaces all 16-bit wide marker symbols by looking up the referenced 8-bit symbols in @p window.
     *
     * The branchy MapMarkers path avoids building the 64 KiB LUT, which is only worthwhile for small replacements.
     * benchmarkMarkerReplacement, 32 KiB window, run-structured ~50% marker data, minimum of 20 runs,
     * (branchy MapMarkers -> full-window LUT):
     * @verbatim
     * Ryzen 3900X:
     *   Clang 20:
     *     1K: 0.66 us -> 1.09 us (1.65x)
     *     2K: 1.33 us -> 1.38 us (1.04x)
     *     3K: 2.02 us -> 1.65 us (0.82x)
     *   Clang 22:
     *     1K: 0.68 us -> 1.08 us (1.59x)
     *     2K: 1.29 us -> 1.36 us (1.05x)
     *     3K: 1.95 us -> 1.65 us (0.85x)
     *   GCC 14:
     *     1K: 1    us -> 1.1  us (1.1x)
     *     2K: 2.06 us -> 1.31 us (0.64x)
     *     3K: 3.09 us -> 1.53 us (0.50x)
     *   GCC 16:
     *     1K: 1.1  us -> 1.09 us (0.99x)
     *     2K: 2.19 us -> 1.3  us (0.59x)
     *     3K: 2.78 us -> 1.52 us (0.55x)
     * @endverbatim
     * The automatic marker resolution in Block::read cannot happen before MAX_WINDOW_SIZE bytes have been decoded,
     * so production marker vectors are normally at least 32 KiB. Shorter vectors are tails or synthetic inputs.
     * Clang unrolls the LUT loop four times; GCC keeps it scalar. The benchmark below shows the crossover around
     * 2-3 KiB, so the default is 2 KiB. The parameter allows per-target tuning.
     *
     * @param minimumReplacementSizeForBranchlessLUT Replacement sizes at or above this use the 64 KiB LUT
     *        instead of the branchy MapMarkers path. Exposed so that benchmarks can vary the threshold.
     * @note Probably should not be called internally because it is allowed to be shadowed by a child class method.
     */
    void
    replaceMarkers( WindowView const& window,
                    size_t const      minimumReplacementSizeForBranchlessLUT = 2_Ki );

    /**
     * Returns the last 32 KiB decoded bytes. This can be called after decoding a block has finished
     * and then can be used to store and load it with deflate::Block::setInitialWindow to restart decoding
     * with the next block. Because this is not supposed to be called very often, it returns a copy of
     * the data instead of views.
     */
    [[nodiscard]] DecodedVector
    getLastWindow( WindowView const& previousWindow ) const
    {
        return getWindowAt( previousWindow, size() );
    }

    /**
     * A simple helper that takes compressed window and only bothers decompressing it when it is actually required.
     * @tparam CompressedWindow: Anything with a decompress() method, e.g., CompressedVector<FasterVector<uint8_t> >
     */
    template<typename Container = FasterVector<uint8_t> >
    [[nodiscard]] DecodedVector
    getLastWindow( CompressedVector<Container> const& compressedPreviousWindow ) const
    {
        if ( dataSize() >= MAX_WINDOW_SIZE ) {
            /* Don't bother decompressing the window if we do not need it. */
            return getWindowAt( {}, size() );
        }
        if ( const auto previousWindow = compressedPreviousWindow.decompress() ) {
            return getWindowAt( *previousWindow, size() );
        }
        throw std::logic_error( "[getLastWindow] Failed to decompress previous window!" );
    }

    /**
     * @param skipBytes The number of bits to shift the previous window and fill it with new data.
     *        A value of 0 would simply return @p previousWindow while a value equal to size() would return
     *        the window as it would be after this whole block.
     * @note Should only be called after @ref applyWindow because @p skipBytes larger than @ref dataSize will throw.
     * @note Probably should not be called internally because it is allowed to be shadowed by a child class method.
     */
    [[nodiscard]] DecodedVector
    getWindowAt( WindowView const& previousWindow,
                 size_t            skipBytes ) const;

    void
    shrinkToFit()
    {
        for ( auto& container : dataBuffers ) {
            container.shrink_to_fit();
        }
    #ifdef RAPIDGZIP_PACKED_MARKERS
        for ( auto& chunk : dataWithMarkers ) {
            chunk.shrinkToFit();
        }
        /* Do not shrink resolvedPackedMarkers: @ref data holds views into those buffers. */
    #else
        for ( auto& container : dataWithMarkers ) {
            container.shrink_to_fit();
        }
    #endif
    }

    /**
     * Check decoded blocks that account for possible markers whether they actually contain markers and, if not so,
     * convert and move them to actual decoded data.
     */
    void
    cleanUnmarkedData();

#if defined( TEST_DECODED_DATA ) && !defined( RAPIDGZIP_PACKED_MARKERS )
    [[nodiscard]] const std::vector<MarkerVector>&
    getDataWithMarkers() const noexcept
    {
        return dataWithMarkers;
    }

    [[nodiscard]] const std::vector<VectorView<uint8_t> >&
    getData() const noexcept
    {
        return data;
    }
#endif

private:
    /**
     * Use vectors of vectors to avoid reallocations. The order of this data is:
     * - @ref dataWithMarkers (front to back)
     * - @ref data (front to back)
     * This order is fixed because there should be no reason for markers after we got enough data without markers!
     * There is no append( DecodedData ) method because this property might not be retained after using
     * @ref cleanUnmarkedData.
     */
#ifdef RAPIDGZIP_PACKED_MARKERS
    std::vector<PackedMarkerData> dataWithMarkers;
    std::vector<PackedMarkerData> resolvedPackedMarkers;
#else
    std::vector<MarkerVector> dataWithMarkers;
    std::vector<MarkerVector> reusedDataBuffers;
#endif
    std::vector<DecodedVector> dataBuffers;
    std::vector<VectorView<uint8_t> > data;
};


inline AppendStatistics
DecodedData::append( DecodedDataView const& buffers )
{
    AppendStatistics result;

#ifdef RAPIDGZIP_PACKED_MARKERS
    if ( buffers.dataWithMarkersSize() > 0 ) {
        if ( !data.empty() ) {
            throw std::invalid_argument( "It is not allowed to append data with markers when fully decoded data "
                                         "has already been appended because the ordering will be wrong!" );
        }

        const auto tMarkerStart = now();
        for ( const auto& buffer : buffers.dataWithMarkers ) {
            if ( buffer.empty() ) {
                continue;
            }
            dataWithMarkers.emplace_back();
            /* Dense speculative buffers are common because markers propagate through back-references.
             * Keep the fast 16-bit AVX2 LUT path for those and use the packed format only for sparse
             * buffers, where skipping literal bytes actually pays off. */
            bool forceRaw = false;
            if ( !buffer.empty() ) {
                const auto stride = std::max<size_t>( 1, buffer.size() / 256 );
                size_t markerSamples = 0;
                size_t samples = 0;
                for ( size_t i = 0; i < buffer.size(); i += stride ) {
                    markerSamples += buffer[i] > std::numeric_limits<uint8_t>::max();
                    ++samples;
                }
                forceRaw = markerSamples * 10 > samples;  /* More than 10% markers. */
            }
            dataWithMarkers.back().append( buffer.data(), buffer.size(), forceRaw );
        }
        result.markerAppendDuration = duration( tMarkerStart );
    }
#else
    static constexpr auto ALLOCATION_CHUNK_SIZE = 128_Ki;
    const auto& appendToEquallySizedChunks =
        [] ( auto&       targetChunks,
             const auto& buffer )
        {
            constexpr auto ALLOCATION_ELEMENT_COUNT = ALLOCATION_CHUNK_SIZE / sizeof( targetChunks[0][0] );

            if ( targetChunks.empty() ) {
                targetChunks.emplace_back().reserve( ALLOCATION_ELEMENT_COUNT );
            }

            for ( size_t nCopied = 0; nCopied < buffer.size(); ) {
                auto& copyTarget = targetChunks.back();
                const auto nFreeElements = copyTarget.capacity() - copyTarget.size();
                if ( nFreeElements == 0 ) {
                    targetChunks.emplace_back().reserve( ALLOCATION_ELEMENT_COUNT );
                    continue;
                }

                const auto nToCopy = std::min( nFreeElements, buffer.size() - nCopied );
                copyTarget.insert( copyTarget.end(), buffer.begin() + nCopied, buffer.begin() + nCopied + nToCopy );
                nCopied += nToCopy;
            }
        };

    if ( buffers.dataWithMarkersSize() > 0 ) {
        if ( !data.empty() ) {
            throw std::invalid_argument( "It is not allowed to append data with markers when fully decoded data "
                                         "has already been appended because the ordering will be wrong!" );
        }

        const auto tMarkerStart = now();
        for ( const auto& buffer : buffers.dataWithMarkers ) {
            appendToEquallySizedChunks( dataWithMarkers, buffer );
        }
        result.markerAppendDuration = duration( tMarkerStart );
    }
#endif

    /* Add complexity to the already complex dataBuffers + data (views) structure by trying to force the
     * dataBuffer chunks to 128 KiB makes no sense because this method for appending views is only called
     * when decompressing with rapidgzip and as soon as we have 32 KiB of symbols, the decompression should
     * delegate to ISA-L except in pathological edge cases such as very large deflate blocks. */
    if ( buffers.dataSize() > 0 ) {
        const auto tAllocationStart = now();
        auto& copied = dataBuffers.emplace_back();
        copied.reserve( buffers.dataSize() );
        const auto tCopyStart = now();

        for ( const auto& buffer : buffers.data ) {
            copied.insert( copied.end(), buffer.begin(), buffer.end() );
        }
        data.emplace_back( copied.data(), copied.size() );
        const auto tCopyEnd = now();

        result.allocationDuration += duration( tAllocationStart, tCopyStart );
        result.copyDuration += duration( tCopyStart, tCopyEnd );
    }

    return result;
}


[[nodiscard]] inline size_t
DecodedData::countMarkerSymbols() const
{
    size_t result{ 0 };
#ifdef RAPIDGZIP_PACKED_MARKERS
    for ( const auto& chunk : dataWithMarkers ) {
        result += chunk.markerCount();
    }
#else
    for ( const auto& chunk : dataWithMarkers ) {
        result += std::count_if( chunk.begin(), chunk.end(),
                                 [] ( const uint16_t symbol ) { return ( symbol & 0xFF00U ) != 0; } );
    }
#endif
    return result;
}


inline void
DecodedData::replaceMarkers( WindowView const& window,
                             const size_t      minimumReplacementSizeForBranchlessLUT )
{
#ifdef RAPIDGZIP_PACKED_MARKERS
    (void)minimumReplacementSizeForBranchlessLUT;
    if ( dataWithMarkers.empty() ) {
        return;
    }

    /* Dense chunks use the old 16-bit AVX2 LUT. Build it once for all raw chunks. */
    const uint8_t* lut = nullptr;
    std::array<uint8_t, 64_Ki> fullWindow{};
    if ( window.size() >= MAX_WINDOW_SIZE ) {
        bool anyRaw = false;
        for ( const auto& chunk : dataWithMarkers ) {
            anyRaw = anyRaw || chunk.isRaw16();
        }
        if ( anyRaw ) {
            std::iota( fullWindow.begin(), fullWindow.begin() + 256U, 0 );
            if constexpr ( MAX_WINDOW_SIZE > 256U ) {
                std::memset( fullWindow.data() + 256U, 0, MAX_WINDOW_SIZE - 256U );
            }
            std::copy_n( window.end() - MAX_WINDOW_SIZE, MAX_WINDOW_SIZE, fullWindow.begin() + MAX_WINDOW_SIZE );
            lut = fullWindow.data();
        }
    }

    std::vector<VectorView<uint8_t> > dataViews;
    dataViews.reserve( dataWithMarkers.size() + data.size() );
    for ( auto& chunk : dataWithMarkers ) {
        chunk.replace( window.data(), window.size(), lut );
        dataViews.emplace_back( chunk.data() );
    }
    std::move( data.begin(), data.end(), std::back_inserter( dataViews ) );

    /* Keep the packed arenas alive because @ref data now points into them. Moving the chunk objects
     * does not move their heap buffers. */
    resolvedPackedMarkers.insert( resolvedPackedMarkers.end(),
                                  std::make_move_iterator( dataWithMarkers.begin() ),
                                  std::make_move_iterator( dataWithMarkers.end() ) );
    dataWithMarkers.clear();
    std::swap( data, dataViews );
    return;
#else
    const auto replacementSize = dataWithMarkersSize();
    if ( replacementSize == 0 ) {
        dataWithMarkers.clear();
        return;
    }

    /* For maximum size windows, we can skip one check because even UINT16_MAX is valid. */
    static_assert( std::numeric_limits<uint16_t>::max() - MAX_WINDOW_SIZE + 1U == MAX_WINDOW_SIZE );
    if ( window.size() >= MAX_WINDOW_SIZE ) {
        if ( replacementSize >= minimumReplacementSizeForBranchlessLUT ) {
            const auto fullWindow =
                [&window] () noexcept
                {
                    /* Do not zero-initialize additionally with {}. It cannot be made constexpr anyway. */
                    std::array<uint8_t, 64_Ki> result;
                    std::iota( result.begin(), result.begin() + 256U, 0 );
                    if constexpr ( MAX_WINDOW_SIZE > 256U ) {
                        std::memset( result.data() + 256U, 0, MAX_WINDOW_SIZE - 256U );
                    }
                    std::copy_n( window.end() - MAX_WINDOW_SIZE, MAX_WINDOW_SIZE, result.begin() + MAX_WINDOW_SIZE );
                    return result;
                }();

            for ( auto& chunk : dataWithMarkers ) {
                auto* const target = reinterpret_cast<uint8_t*>( chunk.data() );
                /* By caching chunk.data() and chunk.size() in the function arguments, it already implicitly
                 * improves aliasing issues (the store target could write over the data and size values)! */
                simd::markerReplacement::replaceInPlace( chunk.data(), target, chunk.size(), fullWindow.data() );
            }
        } else {
            const MapMarkers<true> mapMarkers( window );
            for ( auto& chunk : dataWithMarkers ) {
                /* Do not use std::transform because it allows out-of-order execution and if a later i
                 * is computed first, it might overwrite values that are need for earlier i's because
                 * we are transforming in-place into a vector with smaller element size! */
                auto* const target = reinterpret_cast<uint8_t*>( chunk.data() );
                const auto chunkSize = chunk.size();
                const auto* const chunkData = chunk.data();
                for ( size_t i = 0; i < chunkSize; ++i ) {
                    target[i] = mapMarkers( chunkData[i] );
                }
            }
        }
    } else {
        const MapMarkers<false> mapMarkers( window );
        for ( auto& chunk : dataWithMarkers ) {
            auto* const target = reinterpret_cast<uint8_t*>( chunk.data() );
            const auto chunkSize = chunk.size();
            const auto* const chunkData = chunk.data();
            /* Do not use std::transform because it allows out-of-order execution! */
            for ( size_t i = 0; i < chunkSize; ++i ) {
                target[i] = mapMarkers( chunkData[i] );
            }
        }
    }

    if ( !reusedDataBuffers.empty() ) {
        throw std::logic_error( "It seems like data already was replaced but we still got markers!" );
    }
    std::swap( reusedDataBuffers, dataWithMarkers );

    /* Prepend a VectorView to @ref data for each reused chunk buffer. */
    std::vector<VectorView<uint8_t> > dataViews;
    dataViews.reserve( reusedDataBuffers.size() + data.size() );
    for ( auto& chunk : reusedDataBuffers ) {
        /**
         * @todo Note that this leaves half of the chunk space unused because the number of elements stays
         *       the same while the element type size is halved. I assume that shrink_to_fit would be
         *       expensive. Therefore, it would be nice to simple join neihgboring chunks to fill all available
         *       space and free the rest of the chunks. But, depending on the individual chunk sizes,
         *       this can become complex.
         * @note It is kind of an exception that this works! Because reinterpret_cast with target types
         *       (unsigned) char* are excepted from the strict aliasing rules. For other types,
         *       it would be undefined behavior, e.g., trying to reuse a vector of uint32_t as uint16_t!
         * @see https://en.cppreference.com/w/cpp/language/reinterpret_cast#Type_aliasing
         */
        dataViews.emplace_back( reinterpret_cast<uint8_t*>( chunk.data() ), chunk.size() );
    }
    std::move( data.begin(), data.end(), std::back_inserter( dataViews ) );
    std::swap( data, dataViews );

    dataWithMarkers.clear();
#endif
}


[[nodiscard]] inline DecodedVector
DecodedData::getWindowAt( WindowView const& previousWindow,
                          size_t const      skipBytes ) const
{
    if ( skipBytes > size() ) {
        throw std::invalid_argument( "Amount of bytes to skip is larger than this block!" );
    }

    DecodedVector window( MAX_WINDOW_SIZE );
    const auto windowSize = window.size();
    auto* const windowData = window.data();
    const auto previousWindowSize = previousWindow.size();
    const auto* const previousWindowData = previousWindow.data();
    size_t prefilled{ 0 };
    if ( skipBytes < MAX_WINDOW_SIZE ) {
        const auto lastBytesToCopyFromPrevious = MAX_WINDOW_SIZE - skipBytes;
        if ( lastBytesToCopyFromPrevious <= previousWindowSize ) {
            for ( size_t j = previousWindowSize - lastBytesToCopyFromPrevious; j < previousWindowSize;
                  ++j, ++prefilled )
            {
                windowData[prefilled] = previousWindowData[j];
            }
            // prefilled = lastBytesToCopyFromPrevious = MAX_WINDOW_SIZE - skipBytes
        } else {
            /* If previousWindow.size() < MAX_WINDOW_SIZE, which might happen at the start of streams,
             * then behave as if previousWindow was padded with leading zeros. */
            const auto zerosToFill = lastBytesToCopyFromPrevious - previousWindowSize;
            for ( ; prefilled < zerosToFill; ++prefilled ) {
                windowData[prefilled] = 0;
            }

            for ( size_t j = 0; j < previousWindowSize; ++j, ++prefilled ) {
                windowData[prefilled] = previousWindowData[j];
            }
            // prefilled = lastBytesToCopyFromPrevious - previousWindow.size() + previousWindow.size()
        }
        assert( prefilled == MAX_WINDOW_SIZE - skipBytes );
    }

    const auto remainingBytes = windowSize - prefilled;

    /* Skip over skipBytes in data and then copy the last remainingBytes before it. */
    auto offset = skipBytes - remainingBytes;
    /* if skipBytes < MAX_WINDOW_SIZE
     *     offset = skipBytes - ( window.size() - ( MAX_WINDOW_SIZE - skipBytes ) ) = 0
     * if skipBytes >= MAX_WINDOW_SIZE
     *     offset = skipBytes - ( window.size() - 0 ) */

#ifdef RAPIDGZIP_PACKED_MARKERS
    for ( const auto& chunk : dataWithMarkers ) {
        const auto chunkSize = chunk.size();
        if ( prefilled >= windowSize ) {
            break;
        }
        if ( offset >= chunkSize ) {
            offset -= chunkSize;
            continue;
        }
        const auto nToCopy = std::min( chunkSize - offset, windowSize - prefilled );
        chunk.copyRange( offset, nToCopy, windowData + prefilled,
                         previousWindowData, previousWindowSize );
        prefilled += nToCopy;
        offset = 0;
    }
#else
    const auto copyFromDataWithMarkers =
        [this, &offset, &prefilled, windowData, windowSize] ( const auto& mapMarker )
        {
            for ( const auto& chunk : dataWithMarkers ) {
                const auto chunkSize = chunk.size();
                if ( prefilled >= windowSize ) {
                    break;
                }

                if ( offset >= chunkSize ) {
                    offset -= chunkSize;
                    continue;
                }

                const auto* const chunkData = chunk.data();
                for ( size_t i = offset; ( i < chunkSize ) && ( prefilled < windowSize ); ++i, ++prefilled ) {
                    windowData[prefilled] = mapMarker( chunkData[i] );
                }
                offset = 0;
            }
        };

    if ( previousWindowSize >= MAX_WINDOW_SIZE ) {
        copyFromDataWithMarkers( MapMarkers</* full window */ true>( previousWindow ) );
    } else {
        copyFromDataWithMarkers( MapMarkers</* full window */ false>( previousWindow ) );
    }
#endif

    for ( const auto& chunk : data ) {
        const auto chunkSize = chunk.size();
        if ( prefilled >= windowSize ) {
            break;
        }

        if ( offset >= chunkSize ) {
            offset -= chunkSize;
            continue;
        }

        const auto* const chunkData = chunk.data();
        for ( size_t i = offset; ( i < chunkSize ) && ( prefilled < windowSize ); ++i, ++prefilled ) {
            windowData[prefilled] = chunkData[i];
        }
        offset = 0;
    }

    return window;
}


inline void
DecodedData::cleanUnmarkedData()
{
#ifdef RAPIDGZIP_PACKED_MARKERS
    while ( !dataWithMarkers.empty() ) {
        auto& chunk = dataWithMarkers.back();
        /* Raw chunks deliberately keep their 16-bit layout until replacement. The conservative
         * marker-count path handles them; do not move a raw chunk as if it were 8-bit. */
        if ( chunk.isRaw16() ) {
            break;
        }
        const auto lastMarker = chunk.lastMarkerPosition();
        if ( lastMarker >= chunk.size() ) {
            /* No markers at all: the 8-bit payload can move to the resolved data unchanged. */
            resolvedPackedMarkers.emplace_back( std::move( chunk ) );
            dataWithMarkers.pop_back();
            data.insert( data.begin(), resolvedPackedMarkers.back().data() );
            continue;
        }

        /* Keep the marker prefix and move the clean suffix after the last marker to @ref data. */
        const auto suffixStart = lastMarker + 1;
        if ( suffixStart < chunk.size() ) {
            const auto suffixSize = chunk.size() - suffixStart;
            const auto chunkData = chunk.data();
            auto downcasted = dataBuffers.emplace( dataBuffers.begin(), suffixSize );
            std::memcpy( downcasted->data(), chunkData.data() + suffixStart, suffixSize );
            data.insert( data.begin(), VectorView<uint8_t>( downcasted->data(), downcasted->size() ) );
            chunk.truncate( suffixStart );
        }
        break;
    }
#else
    while ( !dataWithMarkers.empty() ) {
        const auto& toDowncast = dataWithMarkers.back();
        /* Try to not only downcast whole chunks of data but also as many bytes as possible for the last chunk. */
        const auto marker = std::find_if(
            toDowncast.rbegin(), toDowncast.rend(),
            [] ( auto value ) { return value > std::numeric_limits<uint8_t>::max(); } );

        const auto sizeWithoutMarkers = static_cast<size_t>( std::distance( toDowncast.rbegin(), marker ) );
        auto downcasted = dataBuffers.emplace( dataBuffers.begin(), sizeWithoutMarkers );
        data.insert( data.begin(), VectorView<uint8_t>( downcasted->data(), downcasted->size() ) );
        std::transform( marker.base(), toDowncast.end(), downcasted->begin(),
                        [] ( auto symbol ) { return static_cast<uint8_t>( symbol ); } );

        if ( marker == toDowncast.rend() ) {
            dataWithMarkers.pop_back();
        } else {
            dataWithMarkers.back().resize( dataWithMarkers.back().size() - sizeWithoutMarkers );
            break;
        }
    }
#endif

    shrinkToFit();
}


/**
 * m rapidgzip && src/tools/rapidgzip -v -d -c -P 0 4GiB-base64.gz | wc -c
 * Non-polymorphic: Decompressed in total 4294967296 B in 1.49444 s -> 2873.96 MB/s
 * With virtual ~DecodedData() = default: Decompressed in total 4294967296 B in 3.58325 s -> 1198.62 MB/s
 * I don't know why it happens. Maybe it affects inline of function calls or moves of instances.
 */
static_assert( !std::is_polymorphic_v<DecodedData>, "Simply making it polymorphic halves performance!" );


#ifdef HAVE_IOVEC
[[nodiscard]] inline std::vector<::iovec>
toIoVec( const DecodedData& decodedData,
         const size_t       offsetInBlock,
         const size_t       dataToWriteSize )
{
    std::vector<::iovec> buffersToWrite;
    for ( auto it = rapidgzip::deflate::DecodedData::Iterator( decodedData, offsetInBlock, dataToWriteSize );
          static_cast<bool>( it ); ++it )
    {
        const auto& [data, size] = *it;
        ::iovec buffer{};
        /* The const_cast should be safe because vmsplice and writev should not modify the input data. */
        buffer.iov_base = const_cast<void*>( reinterpret_cast<const void*>( data ) );;
        buffer.iov_len = size;
        buffersToWrite.emplace_back( buffer );
    }
    return buffersToWrite;
}
#endif  // HAVE_IOVEC
}  // namespace rapidgzip::deflate
