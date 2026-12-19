#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>

#include <core/common.hpp>
#include <core/VectorView.hpp>
#include <core/simd.hpp>
#include <rapidgzip/gzip/definitions.hpp>         // MAX_WINDOW_SIZE


namespace rapidgzip
{
namespace simd
{
namespace markerReplacement
{
/**
 * Replaces 16-bit marker symbols in place with 8-bit bytes. The source and target alias: symbol i
 * starts at byte 2*i and the output byte i is written before symbol i is read again, so a forward
 * pass is safe.
 *
 * The LUT has 64 Ki entries and maps both literal values and marker values to their final byte.
 */
inline void
replaceInPlacePortable( const uint16_t* source,
                        uint8_t*        target,
                        size_t          size,
                        const uint8_t*  lut ) noexcept
{
    for ( size_t i = 0; i < size; ++i ) {
        target[i] = lut[source[i]];
    }
}


#if LIBRAPIDARCHIVE_COMPILE_NEON_KERNELS
/**
 * Markers have a nonzero high byte, while literals are <= 255. Narrow-shift each 16-bit symbol by 8
 * to get the high bytes; vmaxvq_u8 is zero exactly when the whole 16-symbol block is literal. Such
 * blocks are narrowed to bytes directly. Marker blocks fall back to the scalar LUT.
 */
inline void
replaceInPlaceNEON( const uint16_t* source,
                    uint8_t*        target,
                    size_t          size,
                    const uint8_t*  lut ) noexcept
{
    size_t i = 0;
    for ( ; i + 16 <= size; i += 16 ) {
        const auto symbols0 = vld1q_u16( source + i );
        const auto symbols1 = vld1q_u16( source + i + 8 );
        const auto highBytes = vcombine_u8( vshrn_n_u16( symbols0, 8 ), vshrn_n_u16( symbols1, 8 ) );
        if ( vmaxvq_u8( highBytes ) == 0 ) {
            vst1q_u8( target + i, vcombine_u8( vmovn_u16( symbols0 ), vmovn_u16( symbols1 ) ) );
        } else {
            for ( size_t j = i; j < i + 16; ++j ) {
                target[j] = lut[source[j]];
            }
        }
    }
    for ( ; i < size; ++i ) {
        target[i] = lut[source[i]];
    }
}
#endif


#if LIBRAPIDARCHIVE_COMPILE_X86_64_SIMD_KERNELS
#if defined( __SSE2__ )
/**
 * Baseline x86-64 fallback: 8 symbols per block, same idea as the AVX2 kernel. This avoids relying on
 * auto-vectorization for the portable path and is available on every x86-64 CPU.
 */
inline void
replaceInPlaceSSE2( const uint16_t* source,
                    uint8_t*        target,
                    size_t          size,
                    const uint8_t*  lut ) noexcept
{
    size_t i = 0;
    for ( ; i + 8 <= size; i += 8 ) {
        const auto symbols = _mm_loadu_si128( reinterpret_cast<const __m128i*>( source + i ) );
        const auto highByteMask = static_cast<uint32_t>( _mm_movemask_epi8( symbols ) );
        if ( ( highByteMask & 0xAAAAU ) == 0 ) {
            const auto packed = _mm_packus_epi16( symbols, symbols );
            _mm_storel_epi64( reinterpret_cast<__m128i*>( target + i ), packed );
        } else {
            for ( size_t j = i; j < i + 8; ++j ) {
                target[j] = lut[source[j]];
            }
        }
    }
    for ( ; i < size; ++i ) {
        target[i] = lut[source[i]];
    }
}
#endif


/**
 * Markers have a nonzero high byte, while literals are <= 255. movemask_epi8 exposes every high byte
 * at an odd bit position, so a block without any of those bits can be packed directly. Marker blocks
 * fall back to the scalar LUT because a 16-bit gather is not faster than the scalar loop.
 */
__attribute__( ( target( "avx2" ) ) )
inline void
replaceInPlaceAVX2( const uint16_t* source,
                    uint8_t*        target,
                    size_t          size,
                    const uint8_t*  lut ) noexcept
{
    size_t i = 0;
    for ( ; i + 16 <= size; i += 16 ) {
        const auto symbols = _mm256_loadu_si256( reinterpret_cast<const __m256i*>( source + i ) );
        const auto highByteMask = static_cast<uint32_t>( _mm256_movemask_epi8( symbols ) );
        if ( ( highByteMask & 0xAAAAAAAAU ) == 0 ) {
            const auto low = _mm256_castsi256_si128( symbols );
            const auto high = _mm256_extracti128_si256( symbols, 1 );
            _mm_storeu_si128( reinterpret_cast<__m128i*>( target + i ), _mm_packus_epi16( low, high ) );
        } else {
            for ( size_t j = i; j < i + 16; ++j ) {
                target[j] = lut[source[j]];
            }
        }
    }
    for ( ; i < size; ++i ) {
        target[i] = lut[source[i]];
    }
}


__attribute__( ( target( "avx512f,avx512bw" ) ) )
inline void
replaceInPlaceAVX512( const uint16_t* source,
                      uint8_t*        target,
                      size_t          size,
                      const uint8_t*  lut ) noexcept
{
    size_t i = 0;
    for ( ; i + 32 <= size; i += 32 ) {
        const auto symbols = _mm512_loadu_si512( source + i );
        const auto highByteMask = static_cast<uint64_t>( _mm512_movepi8_mask( symbols ) );
        if ( ( highByteMask & 0xAAAAAAAAAAAAAAAAULL ) == 0 ) {
            _mm256_storeu_si256( reinterpret_cast<__m256i*>( target + i ),
                                 _mm512_cvtepi16_epi8( symbols ) );
        } else {
            for ( size_t j = i; j < i + 32; ++j ) {
                target[j] = lut[source[j]];
            }
        }
    }
    for ( ; i < size; ++i ) {
        target[i] = lut[source[i]];
    }
}
#endif


inline void
replaceInPlace( const uint16_t* source,
                uint8_t*        target,
                size_t          size,
                const uint8_t*  lut ) noexcept
{
#if LIBRAPIDARCHIVE_COMPILE_NEON_KERNELS
    replaceInPlaceNEON( source, target, size, lut );
#elif LIBRAPIDARCHIVE_COMPILE_X86_64_SIMD_KERNELS
    using Function = void ( * )( const uint16_t*, uint8_t*, size_t, const uint8_t* ) noexcept;
    static const auto function =
        [] () -> Function
        {
            /* AVX-512 has a 32-symbol all-or-nothing fallback. On the bundled SRR mask the direct
             * kernel is only ~6% ahead of AVX2, and in the full pipeline AVX2 is at least at parity.
             * Keep the AVX-512 kernel for benchmarks, but do not select it automatically. */
            if ( __builtin_cpu_supports( "avx2" ) ) {
                return replaceInPlaceAVX2;
            }
            return replaceInPlacePortable;
        }();
    function( source, target, size, lut );
#else
    replaceInPlacePortable( source, target, size, lut );
#endif
}
}  // namespace markerReplacement
}  // namespace simd


namespace deflate
{
template<bool FULL_WINDOW>
struct MapMarkers
{
    MapMarkers( VectorView<uint8_t> const& window ) :
        m_window( window ),
        m_windowOffset( saturatingSubtraction( m_window.size(), MAX_WINDOW_SIZE ) )
    {
        assert( ( m_window.size() >= MAX_WINDOW_SIZE ) == FULL_WINDOW );
    }

    [[nodiscard]] constexpr uint8_t
    operator()( uint16_t value ) const
    {
        if ( std::in_range<uint8_t>( value ) ) {
            return static_cast<uint8_t>( value );
        }

        if ( value < MAX_WINDOW_SIZE ) {
            throw std::invalid_argument( "Cannot replace unknown 2 B code!" );
        }

        if constexpr ( !FULL_WINDOW ) {
            /* A window smaller than MAX_WINDOW_SIZE is either empty (no window available at all) or a suffix.
             * Marker indices are relative to the start of the full window, so a suffix would need rebasing.
             * Throw instead of silently reading the wrong bytes. */
            throw std::invalid_argument( "Cannot replace marker symbol because the window is smaller than "
                                         "MAX_WINDOW_SIZE!" );
        }

        return m_window[m_windowOffset + ( value - MAX_WINDOW_SIZE )];
    }

private:
    const VectorView<uint8_t> m_window;
    /* Windows larger than MAX_WINDOW_SIZE are treated as suffixes by getWindowAt and the index format. Only
     * their last MAX_WINDOW_SIZE bytes can be referenced by marker symbols. */
    size_t m_windowOffset{ 0 };
};
}  // namespace deflate
}  // namespace rapidgzip
