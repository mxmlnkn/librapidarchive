#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>

#include <core/FasterVector.hpp>
#include <core/common.hpp>
#include <rapidgzip/gzip/definitions.hpp>

#if defined( __x86_64__ ) || defined( __i386__ )
    #include <immintrin.h>
    #define RAPIDGZIP_MARKER_PACKING_X86 1
#else
    #define RAPIDGZIP_MARKER_PACKING_X86 0
#endif


namespace rapidgzip::deflate
{
namespace markerPacking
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


enum class Compaction
{
    PSHUFB,
    PEXT,
};


#if RAPIDGZIP_MARKER_PACKING_X86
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
compact8Pext( const __m128i bytes, const uint32_t mask, uint8_t*& high )
{
    if ( mask == 0 ) {
        return;
    }
    const auto value = static_cast<uint64_t>( _mm_cvtsi128_si64( bytes ) );
    const auto byteMask = _pdep_u64( mask, 0x0101010101010101ULL ) * 0xFFULL;
    const auto packed = _pext_u64( value, byteMask );
    std::memcpy( high, &packed, sizeof( packed ) );
    high += static_cast<size_t>( __builtin_popcount( mask ) );
}


__attribute__( ( target( "avx2,bmi2" ) ) )
inline void
process32Pshufb( const uint16_t* symbols, uint8_t* output, uint64_t& word, uint8_t*& high )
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


__attribute__( ( target( "avx2,bmi2" ) ) )
inline void
process32Pext( const uint16_t* symbols, uint8_t* output, uint64_t& word, uint8_t*& high )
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
    compact8Pext( lowHalf, mask & 0xFFU, high );
    compact8Pext( _mm_srli_si128( lowHalf, 8 ), ( mask >> 8U ) & 0xFFU, high );
    compact8Pext( highHalf, ( mask >> 16U ) & 0xFFU, high );
    compact8Pext( _mm_srli_si128( highHalf, 8 ), ( mask >> 24U ) & 0xFFU, high );
}
#endif


template<Compaction COMPACTION>
class PackedMarkerData
{
public:
    static constexpr size_t GROUP_SIZE = 64;

    void
    reserve( size_t size )
    {
        m_data.reserve( m_data.size() + size );
        m_bitmap.reserve( m_bitmap.size() + ( size + GROUP_SIZE - 1 ) / GROUP_SIZE );
        m_highBytes.reserve( m_highCount + size + 32 );
    }

    void
    append( const uint16_t* source,
            size_t          size )
    {
        const auto oldSize = m_data.size();
        const auto oldWordCount = m_bitmap.size();
        const auto newWordCount = ( oldSize + size + GROUP_SIZE - 1 ) / GROUP_SIZE;

        m_data.resize( oldSize + size );
        m_bitmap.resize( newWordCount );
        std::fill( m_bitmap.begin() + static_cast<std::ptrdiff_t>( oldWordCount ), m_bitmap.end(), 0 );

        /* Worst-case slack so the 8-byte compaction stores never reallocate. */
        m_highBytes.resize( m_highCount + size + 32 );

        auto* const data = m_data.data() + oldSize;
        auto* high = m_highBytes.data() + m_highCount;

        size_t i = 0;
        if ( m_useAVX2 ) {
            i = appendAVX2( source, size, oldSize, data, m_bitmap.data(), high );
        }
        for ( ; i < size; ++i ) {
            const auto value = source[i];
            data[i] = static_cast<uint8_t>( value );
            if ( value > std::numeric_limits<uint8_t>::max() ) {
                const auto position = oldSize + i;
                m_bitmap[position / GROUP_SIZE] |= uint64_t( 1 ) << ( position % GROUP_SIZE );
                *high++ = static_cast<uint8_t>( ( value >> 8U ) & 0x7FU );
            }
        }

        m_highCount = static_cast<size_t>( high - m_highBytes.data() );
        m_highBytes.resize( m_highCount );
    }

    void
    replace( const uint8_t* window,
             size_t const   windowSize = MAX_WINDOW_SIZE )
    {
        size_t highIndex = 0;
        const auto wordCount = m_bitmap.size();
        for ( size_t wordIndex = 0; wordIndex < wordCount; ++wordIndex ) {
            uint64_t word = m_bitmap[wordIndex];
            if ( word == 0 ) {
                continue;
            }

            auto* const bytes = m_data.data() + wordIndex * GROUP_SIZE;
            const auto elementsInWord = std::min( GROUP_SIZE, m_data.size() - wordIndex * GROUP_SIZE );
            const auto validMask = elementsInWord == GROUP_SIZE
                                   ? ~uint64_t( 0 )
                                   : ( ( uint64_t( 1 ) << elementsInWord ) - 1U );
            word &= validMask;

            if ( ( word == validMask ) && ( windowSize >= MAX_WINDOW_SIZE ) ) {
                for ( size_t k = 0; k < elementsInWord; ++k ) {
                    const auto index = static_cast<uint32_t>( m_highBytes[highIndex++] ) << 8U | bytes[k];
                    bytes[k] = window[index];
                }
                continue;
            }

            while ( word != 0 ) {
                const auto bit = static_cast<size_t>( __builtin_ctzll( word ) );
                word &= word - 1U;
                const auto index = static_cast<uint32_t>( m_highBytes[highIndex++] ) << 8U | bytes[bit];
                bytes[bit] = windowSize >= MAX_WINDOW_SIZE
                             ? window[index]
                             : ( index < windowSize ? window[index] : 0 );
            }
        }
        m_bitmap.clear();
        m_highBytes.clear();
        m_highCount = 0;
    }

    [[nodiscard]] size_t
    size() const noexcept
    {
        return m_data.size();
    }

    [[nodiscard]] size_t
    sizeInBytes() const noexcept
    {
        return m_data.size() + m_bitmap.size() * sizeof( uint64_t ) + m_highCount;
    }

    [[nodiscard]] size_t
    markerCount() const noexcept
    {
        size_t result = 0;
        for ( const auto word : m_bitmap ) {
            result += static_cast<size_t>( __builtin_popcountll( word ) );
        }
        return result;
    }

    [[nodiscard]] const FasterVector<uint8_t>&
    data() const noexcept
    {
        return m_data;
    }

private:
    [[nodiscard]] static bool
    hasAVX2() noexcept
    {
    #if RAPIDGZIP_MARKER_PACKING_X86
        static const bool supported = __builtin_cpu_supports( "avx2" ) && __builtin_cpu_supports( "bmi2" );
        return supported;
    #else
        return false;
    #endif
    }

#if RAPIDGZIP_MARKER_PACKING_X86
    __attribute__( ( target( "avx2,bmi2" ) ) )
    size_t
    appendAVX2( const uint16_t* source,
                size_t          size,
                size_t          oldSize,
                uint8_t*        data,
                uint64_t*       bitmap,
                uint8_t*&       high )
    {
        /* Head: fill the current bitmap word if the destination does not start on a word boundary. */
        size_t i = 0;
        if ( const auto remainder = oldSize % GROUP_SIZE; remainder != 0 ) {
            const auto headSize = std::min( size, GROUP_SIZE - remainder );
            uint64_t word = bitmap[oldSize / GROUP_SIZE];
            for ( size_t j = 0; j < headSize; ++j ) {
                const auto value = source[j];
                data[j] = static_cast<uint8_t>( value );
                if ( value > 255U ) {
                    word |= uint64_t( 1 ) << ( remainder + j );
                    *high++ = static_cast<uint8_t>( ( value >> 8U ) & 0x7FU );
                }
            }
            bitmap[oldSize / GROUP_SIZE] = word;
            i = headSize;
        }

        for ( ; i + GROUP_SIZE <= size; i += GROUP_SIZE ) {
            const auto position = oldSize + i;
            uint64_t lowWord = 0;
            uint64_t highWord = 0;
            if constexpr ( COMPACTION == Compaction::PSHUFB ) {
                process32Pshufb( source + i, data + i, lowWord, high );
                process32Pshufb( source + i + 32, data + i + 32, highWord, high );
            } else {
                process32Pext( source + i, data + i, lowWord, high );
                process32Pext( source + i + 32, data + i + 32, highWord, high );
            }
            bitmap[position / GROUP_SIZE] = lowWord | ( highWord << 32U );
        }
        return i;
    }
#endif

private:
    bool m_useAVX2{ hasAVX2() };
    FasterVector<uint8_t> m_data;
    FasterVector<uint64_t> m_bitmap;
    FasterVector<uint8_t> m_highBytes;
    size_t m_highCount{ 0 };
};


/**
 * Fallback idea: 32-symbol batches, one flag bit per batch. A clean batch is stored as 32 bytes,
 * a batch containing markers as 64 raw bytes. Replacement compacts to the front in place.
 *
 * @note For the microbenchmark this is appended once to an empty buffer, so every batch is aligned.
 */
class BatchedMarkerData
{
public:
    static constexpr size_t BATCH_SIZE = 32;

    void
    append( const uint16_t* source,
            size_t          size )
    {
        const auto oldSize = m_size;
        const auto oldFlagCount = m_flags.size();
        const auto newFlagCount = ( oldSize + size + BATCH_SIZE - 1 ) / BATCH_SIZE;
        m_flags.resize( newFlagCount );
        std::fill( m_flags.begin() + static_cast<std::ptrdiff_t>( oldFlagCount ), m_flags.end(), 0 );

        m_data.resize( m_usedBytes + size * 2 + 32 );

        auto* output = m_data.data() + m_usedBytes;
        size_t i = 0;
        if ( m_useAVX2 ) {
            i = appendAVX2( source, size, oldSize, output );
        }
        if ( i < size ) {
            /* A partial batch must use one representation for all of its elements. */
            const auto position = oldSize + i;
            const auto tailSize = size - i;
            bool hasMarker = false;
            for ( size_t j = 0; j < tailSize; ++j ) {
                hasMarker = hasMarker || ( source[i + j] > 255U );
            }
            if ( hasMarker ) {
                m_flags[position / BATCH_SIZE] |= uint64_t( 1 ) << ( position % BATCH_SIZE );
                for ( size_t j = 0; j < tailSize; ++j ) {
                    output[2 * j] = static_cast<uint8_t>( source[i + j] );
                    output[2 * j + 1] = static_cast<uint8_t>( source[i + j] >> 8U );
                }
                output += tailSize * 2;
            } else {
                for ( size_t j = 0; j < tailSize; ++j ) {
                    output[j] = static_cast<uint8_t>( source[i + j] );
                }
                output += tailSize;
            }
        }

        m_usedBytes = static_cast<size_t>( output - m_data.data() );
        m_size = oldSize + size;
        m_data.resize( m_usedBytes );
    }

    void
    replace( const uint8_t* window,
             size_t const   windowSize = MAX_WINDOW_SIZE )
    {
        auto* source = m_data.data();
        auto* target = m_data.data();
        for ( size_t batch = 0; batch < m_flags.size(); ++batch ) {
            const auto batchStart = batch * BATCH_SIZE;
            const auto elements = std::min( BATCH_SIZE, m_size - batchStart );
            const auto isMarkerBatch = ( m_flags[batch] & 1U ) != 0;

            if ( !isMarkerBatch ) {
                std::memmove( target, source, elements );
                source += elements;
                target += elements;
                continue;
            }

            for ( size_t j = 0; j < elements; ++j ) {
                const auto value = static_cast<uint16_t>( source[2 * j] )
                                   | ( static_cast<uint16_t>( source[2 * j + 1] ) << 8U );
                target[j] = value <= std::numeric_limits<uint8_t>::max()
                            ? static_cast<uint8_t>( value )
                            : ( windowSize >= MAX_WINDOW_SIZE
                                ? window[value - MAX_WINDOW_SIZE]
                                : 0 );
            }
            source += elements * 2;
            target += elements;
        }
        m_flags.clear();
        m_usedBytes = m_size;
        m_data.resize( m_usedBytes );
    }

    [[nodiscard]] size_t
    size() const noexcept
    {
        return m_size;
    }

    [[nodiscard]] size_t
    sizeInBytes() const noexcept
    {
        return m_usedBytes + m_flags.size() * sizeof( uint64_t );
    }

    [[nodiscard]] size_t
    markerCount() const noexcept
    {
        size_t result = 0;
        for ( const auto word : m_flags ) {
            result += static_cast<size_t>( __builtin_popcountll( word ) );
        }
        return result;
    }

    [[nodiscard]] const FasterVector<uint8_t>&
    data() const noexcept
    {
        return m_data;
    }

private:
    [[nodiscard]] static bool
    hasAVX2() noexcept
    {
    #if RAPIDGZIP_MARKER_PACKING_X86
        static const bool supported = __builtin_cpu_supports( "avx2" );
        return supported;
    #else
        return false;
    #endif
    }

#if RAPIDGZIP_MARKER_PACKING_X86
    __attribute__( ( target( "avx2" ) ) )
    size_t
    appendAVX2( const uint16_t* source,
                size_t          size,
                size_t          oldSize,
                uint8_t*&       output )
    {
        size_t i = 0;
        for ( ; i + BATCH_SIZE <= size; i += BATCH_SIZE ) {
            const auto value0 = _mm256_loadu_si256( reinterpret_cast<const __m256i*>( source + i ) );
            const auto value1 = _mm256_loadu_si256( reinterpret_cast<const __m256i*>( source + i + 16 ) );
            const auto mask = static_cast<uint64_t>( static_cast<uint32_t>( _mm256_movemask_epi8( value0 ) ) )
                              | ( static_cast<uint64_t>( static_cast<uint32_t>( _mm256_movemask_epi8( value1 ) ) )
                                  << 32U );
            const auto position = oldSize + i;
            const auto batch = position / BATCH_SIZE;

            if ( ( mask & 0xAAAAAAAAAAAAAAAAULL ) == 0 ) {
                const auto packed = _mm256_permute4x64_epi64(
                    _mm256_packus_epi16( value0, value1 ), 0xD8 );
                _mm256_storeu_si256( reinterpret_cast<__m256i*>( output ), packed );
                output += BATCH_SIZE;
            } else {
                _mm256_storeu_si256( reinterpret_cast<__m256i*>( output ), value0 );
                _mm256_storeu_si256( reinterpret_cast<__m256i*>( output + 32 ), value1 );
                m_flags[batch] |= uint64_t( 1 ) << ( position % BATCH_SIZE );
                output += BATCH_SIZE * 2;
            }
        }
        return i;
    }
#endif

private:
    bool m_useAVX2{ hasAVX2() };
    FasterVector<uint8_t> m_data;
    FasterVector<uint64_t> m_flags;
    size_t m_size{ 0 };
    size_t m_usedBytes{ 0 };
};


/**
 * Single-allocation variant of the split format. The data, bitmap, and high bytes live in one buffer
 * so that a chunk needs one allocation instead of three. The high-byte region is reserved worst-case
 * for this prototype; production should size it from a marker-density estimate.
 */
template<Compaction COMPACTION>
class ArenaMarkerData
{
public:
    static constexpr size_t GROUP_SIZE = 64;

    void
    append( const uint16_t* source,
            size_t          size )
    {
        m_size = size;
        m_bitmapWords = ( size + GROUP_SIZE - 1 ) / GROUP_SIZE;
        m_bitmapOffset = ( size + 7 ) & ~size_t( 7 );
        m_highOffset = m_bitmapOffset + m_bitmapWords * sizeof( uint64_t );

        /* Worst-case high bytes, allocated uninitialized with one allocation per chunk. */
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
                if constexpr ( COMPACTION == Compaction::PSHUFB ) {
                    process32Pshufb( source + i, data + i, lowWord, high );
                    process32Pshufb( source + i + 32, data + i + 32, highWord, high );
                } else {
                    process32Pext( source + i, data + i, lowWord, high );
                    process32Pext( source + i + 32, data + i + 32, highWord, high );
                }
                bitmap[i / GROUP_SIZE] = lowWord | ( highWord << 32U );
            }
        }
        for ( ; i < size; ++i ) {
            const auto value = source[i];
            data[i] = static_cast<uint8_t>( value );
            if ( value > 255U ) {
                bitmap[i / GROUP_SIZE] |= uint64_t( 1 ) << ( i % GROUP_SIZE );
                *high++ = static_cast<uint8_t>( ( value >> 8U ) & 0x7FU );
            }
        }

        m_highCount = static_cast<size_t>( high - ( m_storage.get() + m_highOffset ) );
        m_used = m_highOffset + m_highCount;
    }

    void
    replace( const uint8_t* window,
             size_t const   windowSize = MAX_WINDOW_SIZE )
    {
        auto* const data = m_storage.get();
        const auto* const bitmap = reinterpret_cast<const uint64_t*>( m_storage.get() + m_bitmapOffset );
        const auto* high = m_storage.get() + m_highOffset;
        size_t highIndex = 0;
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
            while ( word != 0 ) {
                const auto bit = static_cast<size_t>( __builtin_ctzll( word ) );
                word &= word - 1U;
                const auto index = static_cast<uint32_t>( high[highIndex++] ) << 8U | bytes[bit];
                bytes[bit] = windowSize >= MAX_WINDOW_SIZE
                             ? window[index]
                             : ( index < windowSize ? window[index] : 0 );
            }
        }
        m_used = m_size;
        m_highCount = 0;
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
        return m_highCount;
    }

    [[nodiscard]] VectorView<uint8_t>
    data() const noexcept
    {
        return { m_storage.get(), m_size };
    }

private:
    [[nodiscard]] static bool
    hasAVX2() noexcept
    {
    #if RAPIDGZIP_MARKER_PACKING_X86
        static const bool supported = __builtin_cpu_supports( "avx2" ) && __builtin_cpu_supports( "bmi2" );
        return supported;
    #else
        return false;
    #endif
    }

private:
    bool m_useAVX2{ hasAVX2() };
    std::unique_ptr<uint8_t[]> m_storage;
    size_t m_capacity{ 0 };
    size_t m_used{ 0 };
    size_t m_size{ 0 };
    size_t m_bitmapWords{ 0 };
    size_t m_bitmapOffset{ 0 };
    size_t m_highOffset{ 0 };
    size_t m_highCount{ 0 };
};


/**
 * Production-like chunking: append slices of at most 64 Ki symbols, matching the decoder ring and the
 * 128 KiB target chunks used by DecodedData::append. This keeps allocations in rpmalloc size classes
 * and avoids one giant allocation per multi-MiB chunk.
 */
template<typename Chunk>
class PackedChunks
{
public:
    static constexpr size_t CHUNK_SYMBOLS = 64 * 1024;

    void
    append( const uint16_t* source,
            size_t          size )
    {
        while ( size > 0 ) {
            if ( m_chunks.empty() || ( m_chunks.back().size() >= CHUNK_SYMBOLS ) ) {
                m_chunks.emplace_back();
            }
            auto& chunk = m_chunks.back();
            const auto toAppend = std::min( size, CHUNK_SYMBOLS - chunk.size() );
            chunk.append( source, toAppend );
            source += toAppend;
            size -= toAppend;
        }
    }

    void
    replace( const uint8_t* window,
             size_t const   windowSize = MAX_WINDOW_SIZE )
    {
        for ( auto& chunk : m_chunks ) {
            chunk.replace( window, windowSize );
        }
    }

    [[nodiscard]] size_t
    size() const noexcept
    {
        size_t result = 0;
        for ( const auto& chunk : m_chunks ) {
            result += chunk.size();
        }
        return result;
    }

    [[nodiscard]] size_t
    sizeInBytes() const noexcept
    {
        size_t result = 0;
        for ( const auto& chunk : m_chunks ) {
            result += chunk.sizeInBytes();
        }
        return result;
    }

    [[nodiscard]] bool
    equals( const std::vector<uint8_t>& expected ) const
    {
        size_t offset = 0;
        for ( const auto& chunk : m_chunks ) {
            const auto& data = chunk.data();
            if ( offset + data.size() > expected.size() ) {
                return false;
            }
            if ( std::memcmp( data.data(), expected.data() + offset, data.size() ) != 0 ) {
                return false;
            }
            offset += data.size();
        }
        return offset == expected.size();
    }

private:
    std::vector<Chunk> m_chunks;
};
}  // namespace markerPacking
}  // namespace rapidgzip::deflate
