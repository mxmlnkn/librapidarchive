#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>

#include <core/VectorView.hpp>
#include <core/common.hpp>
#include <rapidgzip/gzip/definitions.hpp>
#include <rapidgzip/MarkerReplacement.hpp>

#if defined( __x86_64__ ) || defined( __i386__ )
    #include <immintrin.h>
    #define RAPIDGZIP_PACKED_MARKERS_X86 1
#else
    #define RAPIDGZIP_PACKED_MARKERS_X86 0
#endif


namespace rapidgzip::deflate
{
namespace packedMarkers
{
/**
 * For an 8-bit mask, a pshufb control that moves the selected bytes of an 8-byte vector to the
 * front and zeroes the rest. Indexes 8..15 use 0x80 because pshufb zeroes those lanes.
 */
inline const std::array<uint64_t, 256>&
shuffleTable()
{
    static const auto table =
        [] ()
        {
            std::array<uint64_t, 256> result{};
            for ( size_t mask = 0; mask < result.size(); ++mask ) {
                uint64_t control = 0x8080808080808080ULL;
                size_t outputIndex = 0;
                for ( size_t bit = 0; bit < 8; ++bit ) {
                    if ( ( mask & ( 1U << bit ) ) != 0 ) {
                        control &= ~( 0xFFULL << ( 8 * outputIndex ) );
                        control |= static_cast<uint64_t>( bit ) << ( 8 * outputIndex );
                        ++outputIndex;
                    }
                }
                result[mask] = control;
            }
            return result;
        }();
    return table;
}


#if RAPIDGZIP_PACKED_MARKERS_X86
__attribute__( ( target( "avx2,bmi2" ) ) )
inline void
compact8Pshufb( const __m128i bytes, const uint32_t mask, uint8_t*& high )
{
    if ( mask == 0 ) {
        return;
    }
    const auto control = _mm_cvtsi64_si128( static_cast<int64_t>( shuffleTable()[mask] ) );
    const auto packed = _mm_shuffle_epi8( bytes, control );
    _mm_storel_epi64( reinterpret_cast<__m128i*>( high ), packed );
    high += static_cast<size_t>( __builtin_popcount( mask ) );
}


__attribute__( ( target( "avx2,bmi2" ) ) )
inline void
process32( const uint16_t* symbols, uint8_t* output, uint64_t& word, uint8_t*& high )
{
    const auto lowMask = _mm256_set1_epi16( 0x00FF );
    const auto value0 = _mm256_loadu_si256( reinterpret_cast<const __m256i*>( symbols ) );
    const auto value1 = _mm256_loadu_si256( reinterpret_cast<const __m256i*>( symbols + 16 ) );
    const auto packedLow = _mm256_permute4x64_epi64(
        _mm256_packus_epi16( _mm256_and_si256( value0, lowMask ),
                             _mm256_and_si256( value1, lowMask ) ), 0xD8 );
    _mm256_storeu_si256( reinterpret_cast<__m256i*>( output ), packedLow );

    const auto packedHigh = _mm256_permute4x64_epi64(
        _mm256_packus_epi16( _mm256_srli_epi16( value0, 8 ),
                             _mm256_srli_epi16( value1, 8 ) ), 0xD8 );
    const auto mask = static_cast<uint32_t>( _mm256_movemask_epi8( packedHigh ) );
    word = mask;
    if ( mask == 0 ) {
        return;
    }

    const auto high7 = _mm256_and_si256( packedHigh, _mm256_set1_epi8( 0x7F ) );
    if ( mask == 0xFFFFFFFFU ) {
        _mm256_storeu_si256( reinterpret_cast<__m256i*>( high ), high7 );
        high += 32;
        return;
    }

    const auto lowHalf = _mm256_castsi256_si128( high7 );
    const auto highHalf = _mm256_extracti128_si256( high7, 1 );
    compact8Pshufb( lowHalf, mask & 0xFFU, high );
    compact8Pshufb( _mm_srli_si128( lowHalf, 8 ), ( mask >> 8U ) & 0xFFU, high );
    compact8Pshufb( highHalf, ( mask >> 16U ) & 0xFFU, high );
    compact8Pshufb( _mm_srli_si128( highHalf, 8 ), ( mask >> 24U ) & 0xFFU, high );
}
#endif
}  // namespace packedMarkers


/**
 * One decoded symbol range that may contain unresolved 16-bit markers.
 *
 * Layout in one uninitialized allocation:
 *   [ 8-bit low byte per symbol | 64-bit marker bitmap | 7-bit high byte per marker ]
 *
 * A marker value is 32768 + i, so its low byte is i & 255 and its high byte is ( i >> 8 ) & 0x7F.
 * Replacement only patches marker bytes; the 8-bit data is already in its final layout.
 */
class PackedMarkerData
{
public:
    static constexpr size_t GROUP_SIZE = 64;

    PackedMarkerData() = default;
    PackedMarkerData( PackedMarkerData&& ) noexcept = default;
    PackedMarkerData& operator=( PackedMarkerData&& ) noexcept = default;
    PackedMarkerData( const PackedMarkerData& ) = delete;
    PackedMarkerData& operator=( const PackedMarkerData& ) = delete;

    /**
     * Appends one symbol range. Each DecodedData chunk is a fresh object and is appended to only once.
     */
    void
    append( const uint16_t* source,
            size_t          size,
            const bool      forceRaw = false )
    {
        m_raw16 = forceRaw;
        if ( m_raw16 ) {
            const auto needed = size * sizeof( uint16_t ) + 32;
            if ( needed > m_capacity ) {
                m_storage.reset( new uint8_t[needed] );
                m_capacity = needed;
            }
            std::memcpy( m_storage.get(), source, size * sizeof( uint16_t ) );
            m_size = size;
            m_used = size * sizeof( uint16_t );
            m_highCount = size;  /* Conservative: raw chunks always take the replacement path. */
            m_bitmapWords = 0;
            m_highOffset = 0;
            return;
        }

        m_size = size;
        m_bitmapWords = ( size + GROUP_SIZE - 1 ) / GROUP_SIZE;
        m_bitmapOffset = ( size + 7 ) & ~size_t( 7 );
        m_highOffset = m_bitmapOffset + m_bitmapWords * sizeof( uint64_t );

        const auto needed = m_highOffset + size + 32;
        if ( needed > m_capacity ) {
            m_storage.reset( new uint8_t[needed] );
            m_capacity = needed;
        }

        auto* const data = m_storage.get();
        auto* const bitmap = reinterpret_cast<uint64_t*>( m_storage.get() + m_bitmapOffset );
        std::fill( bitmap, bitmap + m_bitmapWords, 0 );
        auto* high = m_storage.get() + m_highOffset;

        size_t i = 0;
        if ( m_useAVX2 ) {
            for ( ; i + GROUP_SIZE <= size; i += GROUP_SIZE ) {
                uint64_t lowWord = 0;
                uint64_t highWord = 0;
                packedMarkers::process32( source + i, data + i, lowWord, high );
                packedMarkers::process32( source + i + 32, data + i + 32, highWord, high );
                bitmap[i / GROUP_SIZE] = lowWord | ( highWord << 32U );
            }
        }
        for ( ; i < size; ++i ) {
            const auto value = source[i];
            data[i] = static_cast<uint8_t>( value );
            if ( value > std::numeric_limits<uint8_t>::max() ) {
                bitmap[i / GROUP_SIZE] |= uint64_t( 1 ) << ( i % GROUP_SIZE );
                *high++ = static_cast<uint8_t>( ( value >> 8U ) & 0x7FU );
            }
        }

        m_highCount = static_cast<size_t>( high - ( m_storage.get() + m_highOffset ) );
        m_used = m_highOffset + m_highCount;
    }

    /** Resolves every marker in place. The bitmap and high bytes are dropped after this. */
    void
    replace( const uint8_t* window,
             size_t const   windowSize = MAX_WINDOW_SIZE,
             const uint8_t* lut = nullptr )
    {
        if ( m_raw16 ) {
            auto* const data16 = reinterpret_cast<uint16_t*>( m_storage.get() );
            if ( lut != nullptr ) {
                simd::markerReplacement::replaceInPlace( data16, m_storage.get(), m_size, lut );
            } else if ( windowSize >= MAX_WINDOW_SIZE ) {
                const MapMarkers<true> mapMarkers( { window, windowSize } );
                for ( size_t i = 0; i < m_size; ++i ) {
                    m_storage[i] = mapMarkers( data16[i] );
                }
            } else {
                const MapMarkers<false> mapMarkers( { window, windowSize } );
                for ( size_t i = 0; i < m_size; ++i ) {
                    m_storage[i] = mapMarkers( data16[i] );
                }
            }
            m_used = m_size;
            m_highCount = 0;
            m_raw16 = false;
            return;
        }

        auto* const data = m_storage.get();
        const auto* const bitmap = reinterpret_cast<const uint64_t*>( m_storage.get() + m_bitmapOffset );
        const auto* high = m_storage.get() + m_highOffset;
        size_t highIndex = 0;
        const auto fullWindow = windowSize >= MAX_WINDOW_SIZE;

        for ( size_t wordIndex = 0; wordIndex < m_bitmapWords; ++wordIndex ) {
            uint64_t word = bitmap[wordIndex];
            if ( word == 0 ) {
                continue;
            }
            auto* const bytes = data + wordIndex * GROUP_SIZE;
            const auto elementsInWord = std::min( GROUP_SIZE, m_size - wordIndex * GROUP_SIZE );
            const auto validMask = elementsInWord == GROUP_SIZE
                                   ? ~uint64_t( 0 )
                                   : ( ( uint64_t( 1 ) << elementsInWord ) - 1U );
            word &= validMask;
            if ( word == validMask ) {
                /* Dense marker runs are common because markers propagate through back-references. */
                for ( size_t k = 0; k < elementsInWord; ++k ) {
                    const auto index = static_cast<uint32_t>( high[highIndex++] ) << 8U | bytes[k];
                    bytes[k] = fullWindow
                               ? window[index]
                               : ( index < windowSize ? window[index] : 0 );
                }
                continue;
            }
            while ( word != 0 ) {
                const auto bit = static_cast<size_t>( __builtin_ctzll( word ) );
                word &= word - 1U;
                const auto index = static_cast<uint32_t>( high[highIndex++] ) << 8U | bytes[bit];
                bytes[bit] = fullWindow
                             ? window[index]
                             : ( index < windowSize ? window[index] : 0 );
            }
        }
        m_used = m_size;
        m_highCount = 0;
    }

    /**
     * Copies [offset, offset+count) of the 8-bit low bytes to output and resolves any markers in that
     * range with previousWindow. Used to build a rolling 32 KiB window before replacement.
     */
    void
    copyRange( const size_t   offset,
               const size_t   count,
               uint8_t* const output,
               const uint8_t* previousWindow,
               const size_t   previousWindowSize ) const
    {
        if ( count == 0 ) {
            return;
        }
        if ( m_raw16 ) {
            const auto* const raw = reinterpret_cast<const uint16_t*>( m_storage.get() );
            if ( previousWindowSize >= MAX_WINDOW_SIZE ) {
                const MapMarkers<true> mapMarkers( { previousWindow, previousWindowSize } );
                for ( size_t i = 0; i < count; ++i ) {
                    output[i] = mapMarkers( raw[offset + i] );
                }
            } else {
                const MapMarkers<false> mapMarkers( { previousWindow, previousWindowSize } );
                for ( size_t i = 0; i < count; ++i ) {
                    output[i] = mapMarkers( raw[offset + i] );
                }
            }
            return;
        }
        std::memcpy( output, m_storage.get() + offset, count );
        if ( m_highCount == 0 ) {
            return;
        }

        const auto* const bitmap = reinterpret_cast<const uint64_t*>( m_storage.get() + m_bitmapOffset );
        const auto* const high = m_storage.get() + m_highOffset;
        const auto firstWord = offset / GROUP_SIZE;
        size_t highIndex = 0;
        for ( size_t word = 0; word < firstWord; ++word ) {
            highIndex += static_cast<size_t>( __builtin_popcountll( bitmap[word] ) );
        }
        if ( const auto bitOffset = offset % GROUP_SIZE; bitOffset != 0 ) {
            highIndex += static_cast<size_t>(
                __builtin_popcountll( bitmap[firstWord] & ( ( uint64_t( 1 ) << bitOffset ) - 1U ) ) );
        }

        const auto end = offset + count;
        const auto lastWord = ( end - 1 ) / GROUP_SIZE;
        const auto fullWindow = previousWindowSize >= MAX_WINDOW_SIZE;
        for ( size_t wordIndex = firstWord; wordIndex <= lastWord; ++wordIndex ) {
            uint64_t word = bitmap[wordIndex];
            if ( word == 0 ) {
                continue;
            }
            const auto wordStart = wordIndex * GROUP_SIZE;
            const auto rangeStart = wordStart >= offset ? 0 : offset - wordStart;
            const auto rangeEnd = std::min( GROUP_SIZE, end - wordStart );
            const auto validMask = rangeEnd == GROUP_SIZE
                                   ? ~uint64_t( 0 )
                                   : ( ( uint64_t( 1 ) << rangeEnd ) - 1U );
            word &= validMask;
            if ( rangeStart != 0 ) {
                word &= ~( ( uint64_t( 1 ) << rangeStart ) - 1U );
            }
            while ( word != 0 ) {
                const auto bit = static_cast<size_t>( __builtin_ctzll( word ) );
                word &= word - 1U;
                const auto outputIndex = wordStart + bit - offset;
                const auto inputIndex = static_cast<uint32_t>( high[highIndex++] ) << 8U | output[outputIndex];
                output[outputIndex] = fullWindow
                                      ? previousWindow[inputIndex]
                                      : ( inputIndex < previousWindowSize ? previousWindow[inputIndex] : 0 );
            }
        }
    }

    [[nodiscard]] size_t
    size() const noexcept
    {
        return m_size;
    }

    [[nodiscard]] size_t
    sizeInBytes() const noexcept
    {
        return m_used;
    }

    [[nodiscard]] size_t
    markerCount() const noexcept
    {
        return m_raw16 ? m_size : m_highCount;
    }

    [[nodiscard]] bool
    hasMarkers() const noexcept
    {
        return m_raw16 || ( m_highCount > 0 );
    }


    /** Position of the last marker, or size() if there is none. */
    [[nodiscard]] size_t
    lastMarkerPosition() const noexcept
    {
        if ( m_raw16 ) {
            const auto* const raw = reinterpret_cast<const uint16_t*>( m_storage.get() );
            for ( size_t i = m_size; i-- > 0; ) {
                if ( raw[i] > std::numeric_limits<uint8_t>::max() ) {
                    return i;
                }
            }
            return m_size;
        }
        if ( m_highCount == 0 ) {
            return m_size;
        }
        const auto* const bitmap = reinterpret_cast<const uint64_t*>( m_storage.get() + m_bitmapOffset );
        for ( size_t wordIndex = m_bitmapWords; wordIndex-- > 0; ) {
            const auto elementsInWord = std::min( GROUP_SIZE, m_size - wordIndex * GROUP_SIZE );
            const auto validMask = elementsInWord == GROUP_SIZE
                                   ? ~uint64_t( 0 )
                                   : ( ( uint64_t( 1 ) << elementsInWord ) - 1U );
            const auto word = bitmap[wordIndex] & validMask;
            if ( word != 0 ) {
                return wordIndex * GROUP_SIZE
                       + static_cast<size_t>( 63 - __builtin_clzll( word ) );
            }
        }
        return m_size;
    }

    /** Drops the clean suffix after @p newSize. The bitmap and high bytes are unchanged. */
    void
    truncate( const size_t newSize )
    {
        if ( newSize < m_size ) {
            m_size = newSize;
            if ( m_raw16 ) {
                m_used = m_size * sizeof( uint16_t );
            }
        }
    }

    [[nodiscard]] bool
    isRaw16() const noexcept
    {
        return m_raw16;
    }

    [[nodiscard]] VectorView<uint8_t>
    data() const noexcept
    {
        return { m_storage.get(), m_size };
    }

    /** Releases the unused high-byte capacity. Only worthwhile after replacement. */
    void
    shrinkToFit()
    {
        if ( ( m_used > 0 ) && ( m_used < m_capacity ) ) {
            std::unique_ptr<uint8_t[]> storage{ new uint8_t[m_used] };
            std::memcpy( storage.get(), m_storage.get(), m_used );
            m_storage = std::move( storage );
            m_capacity = m_used;
        }
    }

private:
    [[nodiscard]] static bool
    hasAVX2() noexcept
    {
    #if RAPIDGZIP_PACKED_MARKERS_X86
        static const bool supported = __builtin_cpu_supports( "avx2" ) && __builtin_cpu_supports( "bmi2" );
        return supported;
    #else
        return false;
    #endif
    }

private:
    bool m_useAVX2{ hasAVX2() };
    bool m_raw16{ false };
    std::unique_ptr<uint8_t[]> m_storage;
    size_t m_capacity{ 0 };
    size_t m_used{ 0 };
    size_t m_size{ 0 };
    size_t m_bitmapWords{ 0 };
    size_t m_bitmapOffset{ 0 };
    size_t m_highOffset{ 0 };
    size_t m_highCount{ 0 };
};
}  // namespace rapidgzip::deflate
