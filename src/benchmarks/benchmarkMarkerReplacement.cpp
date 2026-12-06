#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <vector>

#include <core/common.hpp>
#include <rapidgzip/DecodedData.hpp>
#include <rapidgzip/MarkerReplacement.hpp>

#include "MarkerPacking.hpp"


using namespace rapidgzip;


void
replaceInPlace( std::vector<std::uint16_t>&      buffer,
                const std::vector<std::uint8_t>& window )
{
    auto* const replaced = reinterpret_cast<std::uint8_t*>( buffer.data() );
    //#pragma omp parallel for simd  // triggers the domain_error probably because it is in-place!
    for ( size_t i = 0; i < buffer.size(); ++i ) {
        if ( buffer[i] < 256 ) {
            replaced[i] = buffer[i];
        } else if ( buffer[i] >= 32_Ki ) {
            replaced[i] = window[buffer[i] - 32_Ki];
        } else {
            throw std::domain_error( "Illegal marker byte!" );
        }
    }
}


inline void
replaceInPlacePortableRestrictLUT( const std::uint16_t*                         source,
                                   std::uint8_t*                                target,
                                   std::size_t                                  size,
                                   const std::uint8_t* LIBRAPIDARCHIVE_RESTRICT lut ) noexcept
{
    for ( std::size_t i = 0; i < size; ++i ) {
        target[i] = lut[source[i]];
    }
}


void
replaceInPlace2( std::vector<std::uint16_t>&      buffer,
                 const std::vector<std::uint8_t>& window )
{
    auto* const replaced = reinterpret_cast<std::uint8_t*>( buffer.data() );
    //#pragma omp parallel for simd  // triggers the domain_error probably because it is in-place!
    for ( int i = 0; i < static_cast<int>( buffer.size() ); ++i ) {
        if ( ( buffer[i] >= 256 ) && ( buffer[i] < 32_Ki ) ) {
            throw std::domain_error( "Illegal marker byte!" );
        }
        replaced[i] = buffer[i] < 256 ? buffer[i] : window[buffer[i] - 32_Ki];
    }
}


void
replaceInPlaceAlternativeFormat( std::vector<std::uint16_t>&      buffer,
                                 const std::vector<std::uint8_t>& window )
{
    auto* const replaced = reinterpret_cast<std::uint8_t*>( buffer.data() );
    //#pragma omp parallel for simd  // triggers the domain_error probably because it is in-place!
    for ( int i = 0; i < static_cast<int>( buffer.size() ); ++i ) {
        if ( buffer[i] >= 32_Ki + 256 ) {
            throw std::domain_error( "Illegal marker byte!" );
        }
        replaced[i] = buffer[i] < 256 ? buffer[i] : window[buffer[i] - 256];
    }
}


void
replaceInPlaceTransformAlternativeFormat( std::vector<std::uint16_t>&      buffer,
                                          const std::vector<std::uint8_t>& window )
{
    auto* const replaced = reinterpret_cast<std::uint8_t*>( buffer.data() );
    std::transform( buffer.begin(), buffer.end(), replaced,
                    [&window] ( const auto c )
                    {
                        if ( c >= 32_Ki + 256 ) {
                            throw std::domain_error( "Illegal marker byte!" );
                        }
                        return c < 256 ? c : window[c - 256];
                    } );
}


/* This version tries to profit from SIMD even though it is in-place by doing the replacement and
 * compacting in two steps. This *does* lead to improved performance when SIMD is turned but it still
 * is worse than a simple combined loop without SIMD. */
void
replaceInPlaceHalfWindowAlternativeFormat( std::vector<std::uint16_t>&      buffer,
                                           const std::vector<std::uint8_t>& window )
{
    auto* const replaced = reinterpret_cast<std::uint8_t*>( buffer.data() );

    #pragma omp parallel for simd
    for ( int i = 0; i < static_cast<int>( buffer.size() ); ++i ) {  // NOLINT
        if ( buffer[i] >= 32_Ki + 256 ) {
            throw std::domain_error( "Illegal marker byte!" );
        }

        if ( ( buffer[i] >= 256 ) && ( buffer[i] < 16 * 1024 ) ) {
            buffer[i] = window[buffer[i] - 256];
        }
    }

    //#pragma omp parallel for simd  // triggers segfault probably because it is in-place!
    for ( int i = 0; i < static_cast<int>( buffer.size() ); ++i ) {
        replaced[i] = buffer[i] < 256 ? buffer[i] : window[buffer[i] - 256];
    }
}


/* Appending the identity bytes to the window probably not only is able to get rid of the branching
 * inside the replacement loop, it also leads to the whole window being loaded into cache beforehand. */
void
replaceInPlaceExtendedWindowAlternativeFormat( std::vector<std::uint16_t>&      buffer,
                                               const std::vector<std::uint8_t>& window )
{
    auto* const replaced = reinterpret_cast<std::uint8_t*>( buffer.data() );

    std::array<std::uint8_t, 32_Ki + 256> extendedWindow{};
    #pragma omp parallel for simd
    for ( size_t i = 0; i < 256; ++i ) {  // NOLINT
        extendedWindow[i] = i;  // NOLINT
    }
    std::copy( window.begin(), window.end(), extendedWindow.begin() + 256 );

    //#pragma omp parallel for simd  // triggers segfault probably because it is in-place!
    for ( size_t i = 0; i < buffer.size(); ++i ) {
        if ( buffer[i] >= 32_Ki + 256 ) {
            throw std::domain_error( "Illegal marker byte!" );
        }

        replaced[i] = extendedWindow[buffer[i]];
    }
}


void
onlyCompactBufferInPlace( std::vector<std::uint16_t>&      buffer,
                          const std::vector<std::uint8_t>& window [[maybe_unused]] )
{
    auto* const replaced = reinterpret_cast<std::uint8_t*>( buffer.data() );

    /**
     * A non-optimized example compiles to vpunpcklqdq xmm0, xmm1, xmm1 on godbolt with -mavx2.
     *
     * @see Intel 64 and IA-32 Architectures Software Developer’s Manual Volume 2: Instruction Set Reference, A-Z
     * > Interleave low-order quadword from xmm2 and xmm3/m128 into xmm1 register.
     * -> this is only an AVX instruction and there seems to exist an AVX2 one with ymm registers, so not even optimal.
     * I would have expected: VPUNPCKLQDQ __m512i _mm512_unpacklo_epi64(__m512i a, __m512i b);
     *
     * @see http://const.me/articles/simd/simd.pdf
     * > _mm_packus_epi16 does the same but it assumes the input data contains 16-bit unsigned integer
     * > lanes, that one packs each lane into 8-bit unsigned integer using saturation (values that are greater
     * > than 255 are clipped to 255), and returns a value with all 16 values.
     *
     * Note that lookup might be parallelizable with VGATHERDPS (AVX2) but I need 8-bit integer values instead
     * of single-precision (32-bit) floats. That might complicate everything too much for a speed improvement :/
     * I could convert the LUT to contain 32-bit elements but that would be a huge waste of space and would not fit
     * in L1-cache as it increases the 32 KiB buffer to 128 KiB.
     * @see https://stackoverflow.com/a/61703013/2191065
     */
    #pragma omp parallel for simd
    for ( size_t i = 0; i < buffer.size(); ++i ) {
        replaced[i] = buffer[i];
    }
}


void
onlyCompactBufferWithIntermediary( std::vector<std::uint16_t>&      buffer,
                                   const std::vector<std::uint8_t>& window [[maybe_unused]] )
{
    std::vector<std::uint8_t> result( buffer.size() );
    #pragma omp parallel for simd
    for ( size_t i = 0; i < buffer.size(); ++i ) {
        result[i] = buffer[i];
    }
    std::memcpy( buffer.data(), result.data(), result.size() * sizeof( result[0] ) );
}


void
onlyCompactBufferWithIntermediary2( std::vector<std::uint16_t>&      buffer,
                                    const std::vector<std::uint8_t>& window [[maybe_unused]] )
{
    std::vector<std::uint8_t> result( buffer.size() );

    #pragma omp parallel for simd
    for ( size_t i = 0; i < buffer.size(); ++i ) {
        result[i] = buffer[i];
    }

    auto* const __restrict__ replaced = reinterpret_cast<std::uint8_t*>( buffer.data() );
    #pragma omp parallel for simd
    for ( size_t i = 0; i < result.size(); ++i ) {
        replaced[i] = result[i];
    }
}


void
onlyCompactBufferWithIntermediarySwap( std::vector<std::uint16_t>&      buffer,
                                       const std::vector<std::uint8_t>& window [[maybe_unused]] )
{
    std::vector<std::uint16_t> result( buffer.size() );
    auto* const __restrict__ replaced = reinterpret_cast<std::uint8_t*>( result.data() );
    #pragma omp parallel for simd
    for ( size_t i = 0; i < buffer.size(); ++i ) {
        replaced[i] = buffer[i];
    }
    std::swap( buffer, result );
}


void
onlyCompactBufferInPlaceCopy( std::vector<std::uint16_t>&      buffer,
                              const std::vector<std::uint8_t>& window [[maybe_unused]] )
{
    std::copy( buffer.begin(), buffer.end(), reinterpret_cast<std::uint8_t*>( buffer.data() ) );
}


void
compactBuffer( std::vector<std::uint16_t>&      buffer,
               const std::vector<std::uint8_t>& window [[maybe_unused]] )
{
    auto* const target = reinterpret_cast<std::uint8_t*>( buffer.data() );
    for ( size_t i = 0; i < buffer.size(); ++i ) {
        target[i] = static_cast<std::uint8_t>( buffer[i] );
    }
}


template<typename Transform,
         typename Reference>
void
measureByteComparison( const std::vector<std::uint16_t>& buffer,
                       const std::vector<std::uint8_t>&  window,
                       Transform                         transform,
                       Reference                         reference )
{
    auto referenceBuffer = buffer;
    reference( referenceBuffer, window );
    std::vector<std::uint8_t> expected( buffer.size() );
    std::memcpy( expected.data(), referenceBuffer.data(), expected.size() );

    double minTime = std::numeric_limits<double>::infinity();
    size_t nReplaced = 0;
    const auto nRepetitions = 5;
    for ( int iRepetition = 0; iRepetition < nRepetitions; ++iRepetition ) {
        auto copied = buffer;

        const auto t0 = now();
        transform( copied, window );
        minTime = std::min( minTime, duration( t0, now() ) );

        for ( const auto& c : buffer ) {
            if ( c > 128 ) {
                nReplaced++;
            }
        }

        const auto* const result = reinterpret_cast<const std::uint8_t*>( copied.data() );
        if ( !std::equal( result, result + buffer.size(), expected.begin() ) ) {
            throw std::runtime_error( "Result differs from the reference replacement!" );
        }
    }

    std::cout << buffer.size() * 2 << " B in " << minTime << " s -> "
              << static_cast<double>( buffer.size() ) * 2 / 1e6 / minTime << " MB/s, "
              << nReplaced / nRepetitions << " markers\n";
}


template<typename Kernel>
void
measureProductionKernel( const char*                            name,
                         const std::vector<std::uint16_t>&      buffer,
                         const std::vector<std::uint8_t>&       window,
                         const std::array<std::uint8_t, 64_Ki>& lut,
                         Kernel                                 kernel )
{
    std::cout << ( std::stringstream() << "[" << std::setw( 45 ) << std::left << name << "] " ).str();
    /* The kernel uses the precomputed LUT; the window is only needed for the reference. */
    measureByteComparison(
        buffer, window,
        [&lut, kernel] ( auto& transformed, const auto& )
        {
            kernel( transformed.data(),
                    reinterpret_cast<std::uint8_t*>( transformed.data() ),
                    transformed.size(),
                    lut.data() );
        },
        replaceInPlace );
}


[[nodiscard]] std::vector<std::uint16_t>
createRandomBuffer( std::size_t bufferSize )
{
    /* Create half marker bytes / match lengths, half random bytes.  */
    std::vector<std::uint16_t> buffer( bufferSize );
    for ( size_t i = 0; i < buffer.size(); ++i ) {
        const size_t matchLength = 3 + ( rand() % ( 64 - 3 ) );
        const size_t offset = rand() % 32_Ki;
        for ( size_t j = 0; ( j < matchLength ) && ( i < buffer.size() ); ++i, ++j ) {
            buffer[i] = 32_Ki + ( ( offset + j ) % 32_Ki );
        }
        for ( size_t j = 0; ( j < matchLength ) && ( i < buffer.size() ); ++i, ++j ) {
            buffer[i] = rand() % 128;
        }
    }
    return buffer;
}


[[nodiscard]] std::vector<std::uint16_t>
createRandomBufferAlternativeFormat( std::size_t bufferSize )
{
    /* Create half marker bytes / match lengths, half random bytes.  */
    std::vector<std::uint16_t> buffer( bufferSize );
    for ( size_t i = 0; i < buffer.size(); ++i ) {
        const size_t matchLength = 3 + ( rand() % ( 64 - 3 ) );
        const size_t offset = rand() % 32_Ki;
        for ( size_t j = 0; ( j < matchLength ) && ( i < buffer.size() ); ++i, ++j ) {
            buffer[i] = 256 + ( ( offset + j ) % 32_Ki );
        }
        for ( size_t j = 0; ( j < matchLength ) && ( i < buffer.size() ); ++i, ++j ) {
            buffer[i] = rand() % 128;
        }
    }
    return buffer;
}


[[nodiscard]] std::vector<std::uint8_t>
createRandomWindow( std::size_t bufferSize )
{
    /* Create half marker bytes / match lengths, half random bytes.  */
    std::vector<std::uint8_t> buffer( bufferSize );
    for ( auto& c : buffer ) {
        c = 128 + ( rand() % 128 );
    }
    return buffer;
}


inline void
replaceInPlace64Bit( const std::uint16_t* source,
                     std::uint8_t*        target,
                     std::size_t          size,
                     const std::uint8_t*  lut ) noexcept
{
    if constexpr ( ENDIAN != Endian::LITTLE ) {
        simd::markerReplacement::replaceInPlacePortable( source, target, size, lut );
        return;
    }

    std::size_t i = 0;
    for ( ; i + 4 <= size; i += 4 ) {
        std::uint64_t symbols{ 0 };
        std::memcpy( &symbols, source + i, sizeof( symbols ) );
        if ( ( symbols & 0xFF00FF00FF00FF00ULL ) == 0 ) {
            target[i + 0] = static_cast<std::uint8_t>( symbols );
            target[i + 1] = static_cast<std::uint8_t>( symbols >> 16 );
            target[i + 2] = static_cast<std::uint8_t>( symbols >> 32 );
            target[i + 3] = static_cast<std::uint8_t>( symbols >> 48 );
        } else {
            for ( std::size_t j = 0; j < 4; ++j ) {
                target[i + j] = lut[source[i + j]];
            }
        }
    }
    for ( ; i < size; ++i ) {
        target[i] = lut[source[i]];
    }
}


#if LIBRAPIDARCHIVE_COMPILE_X86_64_SIMD_KERNELS
__attribute__( ( target( "avx2" ) ) )
inline void
replaceInPlaceAVX2Groups8( const std::uint16_t* source,
                           std::uint8_t*        target,
                           std::size_t          size,
                           const std::uint8_t*  lut ) noexcept
{
    std::size_t i = 0;
    for ( ; i + 16 <= size; i += 16 ) {
        const auto symbols = _mm256_loadu_si256( reinterpret_cast<const __m256i*>( source + i ) );
        const auto highMask = static_cast<std::uint32_t>( _mm256_movemask_epi8( symbols ) );
        if ( ( highMask & 0xAAAAAAAAU ) == 0 ) {
            const auto low = _mm256_castsi256_si128( symbols );
            const auto high = _mm256_extracti128_si256( symbols, 1 );
            _mm_storeu_si128( reinterpret_cast<__m128i*>( target + i ), _mm_packus_epi16( low, high ) );
            continue;
        }

        const auto processGroup =
            [&] ( const std::size_t group, const __m128i lane )
            {
                if ( ( highMask & ( 0xAAAAU << ( 16 * group ) ) ) == 0 ) {
                    const auto packed = _mm_packus_epi16( lane, lane );
                    _mm_storel_epi64( reinterpret_cast<__m128i*>( target + i + 8 * group ), packed );
                } else {
                    for ( std::size_t j = 0; j < 8; ++j ) {
                        target[i + 8 * group + j] = lut[source[i + 8 * group + j]];
                    }
                }
            };
        processGroup( 0, _mm256_castsi256_si128( symbols ) );
        processGroup( 1, _mm256_extracti128_si256( symbols, 1 ) );
    }
    for ( ; i < size; ++i ) {
        target[i] = lut[source[i]];
    }
}


/**
 * Check a full 16-symbol block at once, but process the literal and marker runs inside it with their
 * actual lengths instead of a fixed group size.
 */
__attribute__( ( target( "avx2" ) ) )
inline void
replaceInPlaceAVX2Runs( const std::uint16_t* source,
                        std::uint8_t*        target,
                        std::size_t          size,
                        const std::uint8_t*  lut ) noexcept
{
    std::size_t i = 0;
    alignas( 16 ) std::uint8_t packedBytes[16];
    for ( ; i + 16 <= size; i += 16 ) {
        const auto symbols = _mm256_loadu_si256( reinterpret_cast<const __m256i*>( source + i ) );
        const auto highMask = static_cast<std::uint32_t>( _mm256_movemask_epi8( symbols ) );
        const auto low = _mm256_castsi256_si128( symbols );
        const auto high = _mm256_extracti128_si256( symbols, 1 );
        _mm_storeu_si128( reinterpret_cast<__m128i*>( packedBytes ), _mm_packus_epi16( low, high ) );

        std::size_t k = 0;
        while ( k < 16 ) {
            if ( ( highMask & ( 1U << ( 2 * k + 1 ) ) ) == 0 ) {
                const auto runStart = k;
                while ( ( k < 16 ) && ( ( highMask & ( 1U << ( 2 * k + 1 ) ) ) == 0 ) ) {
                    ++k;
                }
                std::memcpy( target + i + runStart, packedBytes + runStart, k - runStart );
            } else {
                while ( ( k < 16 ) && ( ( highMask & ( 1U << ( 2 * k + 1 ) ) ) != 0 ) ) {
                    target[i + k] = lut[source[i + k]];
                    ++k;
                }
            }
        }
    }
    for ( ; i < size; ++i ) {
        target[i] = lut[source[i]];
    }
}
#endif


/**
 * Approximate a decoded FASTQ chunk: short marker runs (back-references) separated by longer literal runs.
 * The marker values are consecutive window positions, like a match copy. This is a model, not a dumped
 * SRR mask; the run lengths can be changed to explore sparse, SRR-like, and dense marker distributions.
 */
[[nodiscard]] std::vector<std::uint16_t>
createRunBuffer( std::size_t bufferSize,
                 std::size_t markerRunMin,
                 std::size_t markerRunMax,
                 std::size_t literalRunMin,
                 std::size_t literalRunMax )
{
    std::vector<std::uint16_t> buffer( bufferSize );
    std::size_t i = 0;
    bool markers = false;
    while ( i < buffer.size() ) {
        const auto minLength = markers ? markerRunMin : literalRunMin;
        const auto maxLength = markers ? markerRunMax : literalRunMax;
        const auto runLength = minLength + ( rand() % ( maxLength - minLength + 1 ) );
        const auto offset = static_cast<std::size_t>( rand() % 32_Ki );
        for ( std::size_t j = 0; ( j < runLength ) && ( i < buffer.size() ); ++i, ++j ) {
            buffer[i] = markers ? static_cast<std::uint16_t>( 32_Ki + ( ( offset + j ) % 32_Ki ) )
                                : static_cast<std::uint16_t>( rand() % 256 );
        }
        markers = !markers;
    }
    return buffer;
}


[[nodiscard]] std::array<std::uint8_t, 64_Ki>
createLut( const std::vector<std::uint8_t>& window )
{
    std::array<std::uint8_t, 64_Ki> lut{};
    for ( std::size_t i = 0; i < 256; ++i ) {
        lut[i] = static_cast<std::uint8_t>( i );
    }
    for ( std::size_t i = 0; i < window.size(); ++i ) {
        lut[32_Ki + i] = window[i];
    }
    return lut;
}


inline void
packFourLiterals( const std::uint16_t* source,
                  std::uint8_t*        target ) noexcept
{
    std::uint64_t word{ 0 };
    std::memcpy( &word, source, sizeof( word ) );
    /* Little-endian packing of four 16-bit literals. The benchmark is run on x86 or AArch64. */
    const auto packed = static_cast<std::uint32_t>(
        ( word & 0x000000FFULL )
        | ( ( word >> 8 ) & 0x0000FF00ULL )
        | ( ( word >> 16 ) & 0x00FF0000ULL )
        | ( ( word >> 24 ) & 0xFF000000ULL ) );
    std::memcpy( target, &packed, sizeof( packed ) );
}


/** Portable 64-bit-group kernel: skip the LUT for four consecutive literals. */
inline void
replaceInPlace64BitGroups( const std::uint16_t* source,
                           std::uint8_t*        target,
                           std::size_t          size,
                           const std::uint8_t*  lut ) noexcept
{
    if constexpr ( ENDIAN != Endian::LITTLE ) {
        simd::markerReplacement::replaceInPlacePortable( source, target, size, lut );
        return;
    }

    std::size_t i = 0;
    for ( ; i + 4 <= size; i += 4 ) {
        std::uint64_t word{ 0 };
        std::memcpy( &word, source + i, sizeof( word ) );
        if ( ( word & 0xFF00FF00FF00FF00ULL ) == 0 ) {
            packFourLiterals( source + i, target + i );
        } else {
            for ( std::size_t j = 0; j < 4; ++j ) {
                target[i + j] = lut[source[i + j]];
            }
        }
    }
    for ( ; i < size; ++i ) {
        target[i] = lut[source[i]];
    }
}


#if LIBRAPIDARCHIVE_COMPILE_X86_64_SIMD_KERNELS
__attribute__( ( target( "avx2" ) ) )
inline void
replaceInPlaceAVX2Groups( const std::uint16_t* source,
                          std::uint8_t*        target,
                          std::size_t          size,
                          const std::uint8_t*  lut ) noexcept
{
    std::size_t i = 0;
    for ( ; i + 16 <= size; i += 16 ) {
        const auto symbols = _mm256_loadu_si256( reinterpret_cast<const __m256i*>( source + i ) );
        const auto highMask = static_cast<std::uint32_t>( _mm256_movemask_epi8( symbols ) );
        if ( ( highMask & 0xAAAAAAAAU ) == 0 ) {
            const auto low = _mm256_castsi256_si128( symbols );
            const auto high = _mm256_extracti128_si256( symbols, 1 );
            _mm_storeu_si128( reinterpret_cast<__m128i*>( target + i ), _mm_packus_epi16( low, high ) );
            continue;
        }

        for ( std::size_t group = 0; group < 4; ++group ) {
            const auto* const sourceGroup = source + i + 4 * group;
            auto* const targetGroup = target + i + 4 * group;
            if ( ( highMask & ( 0xAAU << ( 8 * group ) ) ) == 0 ) {
                packFourLiterals( sourceGroup, targetGroup );
            } else {
                for ( std::size_t j = 0; j < 4; ++j ) {
                    targetGroup[j] = lut[sourceGroup[j]];
                }
            }
        }
    }
    for ( ; i < size; ++i ) {
        target[i] = lut[source[i]];
    }
}


__attribute__( ( target( "avx2" ) ) )
inline void
replaceInPlaceAVX2Shave( const std::uint16_t* source,
                         std::uint8_t*        target,
                         std::size_t          size,
                         const std::uint8_t*  lut ) noexcept
{
    std::size_t i = 0;
    for ( ; i + 16 <= size; i += 16 ) {
        const auto symbols = _mm256_loadu_si256( reinterpret_cast<const __m256i*>( source + i ) );
        const auto highMask = static_cast<std::uint32_t>( _mm256_movemask_epi8( symbols ) );
        const auto markerBits = highMask & 0xAAAAAAAAU;
        if ( markerBits == 0 ) {
            const auto low = _mm256_castsi256_si128( symbols );
            const auto high = _mm256_extracti128_si256( symbols, 1 );
            _mm_storeu_si128( reinterpret_cast<__m128i*>( target + i ), _mm_packus_epi16( low, high ) );
            continue;
        }

        const auto firstMarker = static_cast<std::size_t>( __builtin_ctz( markerBits ) / 2 );
        const auto lastMarker = static_cast<std::size_t>( ( 31 - __builtin_clz( markerBits ) ) / 2 );
        for ( std::size_t j = 0; j < firstMarker; ++j ) {
            target[i + j] = source[i + j];
        }
        for ( std::size_t j = firstMarker; j <= lastMarker; ++j ) {
            target[i + j] = lut[source[i + j]];
        }
        for ( std::size_t j = lastMarker + 1; j < 16; ++j ) {
            target[i + j] = source[i + j];
        }
    }
    for ( ; i < size; ++i ) {
        target[i] = lut[source[i]];
    }
}


__attribute__( ( target( "avx512f,avx512bw" ) ) )
inline void
replaceInPlaceAVX512Groups( const std::uint16_t* source,
                            std::uint8_t*        target,
                            std::size_t          size,
                            const std::uint8_t*  lut ) noexcept
{
    std::size_t i = 0;
    for ( ; i + 32 <= size; i += 32 ) {
        const auto symbols = _mm512_loadu_si512( source + i );
        const auto highMask = static_cast<std::uint64_t>( _mm512_movepi8_mask( symbols ) );
        if ( ( highMask & 0xAAAAAAAAAAAAAAAAULL ) == 0 ) {
            _mm256_storeu_si256( reinterpret_cast<__m256i*>( target + i ),
                                 _mm512_cvtepi16_epi8( symbols ) );
            continue;
        }

        for ( std::size_t group = 0; group < 8; ++group ) {
            const auto* const sourceGroup = source + i + 4 * group;
            auto* const targetGroup = target + i + 4 * group;
            if ( ( highMask & ( 0xAAULL << ( 8 * group ) ) ) == 0 ) {
                packFourLiterals( sourceGroup, targetGroup );
            } else {
                for ( std::size_t j = 0; j < 4; ++j ) {
                    targetGroup[j] = lut[sourceGroup[j]];
                }
            }
        }
    }
    for ( ; i < size; ++i ) {
        target[i] = lut[source[i]];
    }
}


__attribute__( ( target( "avx512f,avx512bw" ) ) )
inline void
replaceInPlaceAVX512Shave( const std::uint16_t* source,
                           std::uint8_t*        target,
                           std::size_t          size,
                           const std::uint8_t*  lut ) noexcept
{
    std::size_t i = 0;
    for ( ; i + 32 <= size; i += 32 ) {
        const auto symbols = _mm512_loadu_si512( source + i );
        const auto highMask = static_cast<std::uint64_t>( _mm512_movepi8_mask( symbols ) );
        const auto markerBits = highMask & 0xAAAAAAAAAAAAAAAAULL;
        if ( markerBits == 0 ) {
            _mm256_storeu_si256( reinterpret_cast<__m256i*>( target + i ),
                                 _mm512_cvtepi16_epi8( symbols ) );
            continue;
        }

        const auto firstMarker = static_cast<std::size_t>( __builtin_ctzll( markerBits ) / 2 );
        const auto lastMarker = static_cast<std::size_t>( ( 63 - __builtin_clzll( markerBits ) ) / 2 );
        for ( std::size_t j = 0; j < firstMarker; ++j ) {
            target[i + j] = source[i + j];
        }
        for ( std::size_t j = firstMarker; j <= lastMarker; ++j ) {
            target[i + j] = lut[source[i + j]];
        }
        for ( std::size_t j = lastMarker + 1; j < 32; ++j ) {
            target[i + j] = source[i + j];
        }
    }
    for ( ; i < size; ++i ) {
        target[i] = lut[source[i]];
    }
}
#endif


using ReplacementKernel = void ( * )( const std::uint16_t*, std::uint8_t*, std::size_t, const std::uint8_t* ) noexcept;


void
measureReplacementKernel( std::string_view                       name,
                          const std::vector<std::uint16_t>&      buffer,
                          const std::array<std::uint8_t, 64_Ki>& lut,
                          ReplacementKernel                      kernel )
{
    std::vector<std::uint8_t> reference( buffer.size() );
    for ( std::size_t i = 0; i < buffer.size(); ++i ) {
        reference[i] = lut[buffer[i]];
    }

    double minTime = std::numeric_limits<double>::infinity();
    bool correct = true;
    const auto nRepetitions = 5;
    for ( int r = 0; r < nRepetitions; ++r ) {
        auto copied = buffer;
        auto* const replaced = reinterpret_cast<std::uint8_t*>( copied.data() );
        const auto t0 = now();
        kernel( copied.data(), replaced, copied.size(), lut.data() );
        minTime = std::min( minTime, duration( t0, now() ) );
        correct = correct && ( std::memcmp( copied.data(), reference.data(), reference.size() ) == 0 );
    }

    std::cout << "  " << std::setw( 13 ) << name << ": " << buffer.size() * 2 / 1e6 / minTime << " MB/s"
              << ( correct ? "" : " [INCORRECT]" ) << "\n";
}


void
benchmarkReplacementKernels( const std::vector<std::uint16_t>& buffer,
                             const std::vector<std::uint8_t>&  window,
                             std::string_view                  name )
{
    namespace mr = simd::markerReplacement;
    const auto lut = createLut( window );

    std::size_t markerCount = 0;
    for ( const auto value : buffer ) {
        markerCount += ( value >= 32_Ki ) ? 1 : 0;
    }
    std::cout << "\n[" << name << "] " << markerCount * 100.0 / buffer.size() << "% marker symbols:\n";

    measureReplacementKernel( "portable", buffer, lut, mr::replaceInPlacePortable );
    measureReplacementKernel( "64-bit", buffer, lut, replaceInPlace64Bit );
    measureReplacementKernel( "64-bit groups", buffer, lut, replaceInPlace64BitGroups );
#if LIBRAPIDARCHIVE_COMPILE_X86_64_SIMD_KERNELS
    measureReplacementKernel( "sse2", buffer, lut, mr::replaceInPlaceSSE2 );
    if ( __builtin_cpu_supports( "avx2" ) ) {
        measureReplacementKernel( "avx2", buffer, lut, mr::replaceInPlaceAVX2 );
        measureReplacementKernel( "avx2 runs", buffer, lut, replaceInPlaceAVX2Runs );
        measureReplacementKernel( "avx2 groups8", buffer, lut, replaceInPlaceAVX2Groups8 );
        measureReplacementKernel( "avx2 groups", buffer, lut, replaceInPlaceAVX2Groups );
        measureReplacementKernel( "avx2 shave", buffer, lut, replaceInPlaceAVX2Shave );
    }
    if ( __builtin_cpu_supports( "avx512bw" ) ) {
        measureReplacementKernel( "avx512", buffer, lut, mr::replaceInPlaceAVX512 );
        measureReplacementKernel( "avx512 groups", buffer, lut, replaceInPlaceAVX512Groups );
        measureReplacementKernel( "avx512 shave", buffer, lut, replaceInPlaceAVX512Shave );
    }
#endif
#if LIBRAPIDARCHIVE_COMPILE_NEON_KERNELS
    measureReplacementKernel( "neon", buffer, lut, mr::replaceInPlaceNEON );
#endif
    measureReplacementKernel( "dynamic", buffer, lut, mr::replaceInPlace );
}


void
benchmarkDecodedData( const std::vector<std::uint16_t>& buffer,
                      const std::vector<std::uint8_t>&  window,
                      const size_t                      minimumReplacementSizeForBranchlessLUT )
{
    deflate::DecodedDataView view;
    view.dataWithMarkers[0] = VectorView<std::uint16_t>( buffer.data(), buffer.size() );

    auto referenceBuffer = buffer;
    replaceInPlace( referenceBuffer, window );
    std::vector<std::uint8_t> expected( buffer.size() );
    std::memcpy( expected.data(), referenceBuffer.data(), expected.size() );

    double minTime = std::numeric_limits<double>::infinity();
    size_t nReplaced = 0;
    const auto nRepetitions = 5;
    for ( int iRepetition = 0; iRepetition < nRepetitions; ++iRepetition ) {
        deflate::DecodedData data;
        data.append( view );

        const auto t0 = now();
        data.replaceMarkers( window, minimumReplacementSizeForBranchlessLUT );
        minTime = std::min( minTime, duration( t0, now() ) );

        std::vector<std::uint8_t> actual;
        actual.reserve( buffer.size() );
        for ( auto it = deflate::DecodedData::Iterator( data, 0, data.size() );
              static_cast<bool>( it ); ++it )
        {
            const auto& [viewData, viewSize] = *it;
            const auto* const bytes = reinterpret_cast<const std::uint8_t*>( viewData );
            actual.insert( actual.end(), bytes, bytes + viewSize );
        }
        if ( actual != expected ) {
            throw std::runtime_error( "DecodedData::replaceMarkers result differs from the reference!" );
        }

        for ( const auto& c : buffer ) {
            if ( c > 128 ) {
                nReplaced++;
            }
        }
    }

    std::cout << buffer.size() * 2 << " B in " << minTime << " s -> "
              << static_cast<double>( buffer.size() ) * 2 / 1e6 / minTime << " MB/s, "
              << nReplaced / nRepetitions << " markers\n";
}


/**
 * Measures the two halves of the production marker path separately: the 16-to-16-bit copy in
 * DecodedData::append and the in-place replacement in DecodedData::replaceMarkers. Reporting them
 * separately makes it possible to judge a packed format that changes one half but not the other.
 */
void
benchmarkAppendAndReplace( const std::vector<std::uint16_t>& buffer,
                           const std::vector<std::uint8_t>&  window,
                           std::string_view                  name )
{
    deflate::DecodedDataView view;
    view.dataWithMarkers[0] = VectorView<std::uint16_t>( buffer.data(), buffer.size() );

    auto referenceBuffer = buffer;
    replaceInPlace( referenceBuffer, window );
    std::vector<std::uint8_t> expected( buffer.size() );
    std::memcpy( expected.data(), referenceBuffer.data(), expected.size() );

    const auto validate =
        [] ( const deflate::DecodedData& data,
             const std::vector<std::uint8_t>& reference )
        {
            std::vector<std::uint8_t> actual;
            actual.reserve( reference.size() );
            for ( auto it = deflate::DecodedData::Iterator( data, 0, data.size() );
                  static_cast<bool>( it ); ++it )
            {
                const auto& [viewData, viewSize] = *it;
                const auto* const bytes = reinterpret_cast<const std::uint8_t*>( viewData );
                actual.insert( actual.end(), bytes, bytes + viewSize );
            }
            return actual == reference;
        };

    double minAppend = std::numeric_limits<double>::infinity();
    double minReplace = std::numeric_limits<double>::infinity();
    double minBoth = std::numeric_limits<double>::infinity();
    size_t markerBytes = 0;
    size_t resolvedBytes = 0;
    const auto nRepetitions = 5;
    for ( int iRepetition = 0; iRepetition < nRepetitions; ++iRepetition ) {
        {
            deflate::DecodedData data;
            const auto tAppend = now();
            data.append( view );
            minAppend = std::min( minAppend, duration( tAppend, now() ) );
            markerBytes = data.sizeInBytes();

            const auto tReplace = now();
            data.replaceMarkers( { window.data(), window.size() }, 0 );
            minReplace = std::min( minReplace, duration( tReplace, now() ) );
            resolvedBytes = data.sizeInBytes();

            if ( !validate( data, expected ) ) {
                throw std::runtime_error( "DecodedData append+replace result differs from the reference!" );
            }
        }
        {
            deflate::DecodedData data;
            const auto tBoth = now();
            data.append( view );
            data.replaceMarkers( { window.data(), window.size() }, 0 );
            minBoth = std::min( minBoth, duration( tBoth, now() ) );
        }
    }

    const auto logicalBytes = static_cast<double>( buffer.size() );
    const auto inputBytes = logicalBytes * 2;
    std::cout << "  " << std::setw( 13 ) << name
              << ": append " << std::setw( 8 ) << inputBytes / 1e6 / minAppend << " MB/s"
              << ", replace " << std::setw( 8 ) << inputBytes / 1e6 / minReplace << " MB/s"
              << ", both " << std::setw( 8 ) << inputBytes / 1e6 / minBoth << " MB/s"
              << ", marker storage " << ( markerBytes * 100.0 / logicalBytes ) << "%"
              << " -> " << ( resolvedBytes * 100.0 / logicalBytes ) << "% of logical\n";
}


[[nodiscard]] std::vector<std::uint16_t>
createFragmentedBuffer( const std::size_t bufferSize,
                        const std::size_t markerStride )
{
    std::vector<std::uint16_t> buffer( bufferSize );
    for ( size_t i = 0; i < buffer.size(); ++i ) {
        buffer[i] = ( i % markerStride == 0 )
                    ? static_cast<std::uint16_t>( 32_Ki + ( i % 32_Ki ) )
                    : static_cast<std::uint16_t>( rand() % 256 );
    }
    return buffer;
}


template<typename Packed>
void
measurePackedFormat( const std::vector<std::uint16_t>& buffer,
                     const std::vector<std::uint8_t>&  expected,
                     const std::vector<std::uint8_t>&  window,
                     std::string_view                  label )
{
    const auto nRepetitions = 5;
    double minAppend = std::numeric_limits<double>::infinity();
    double minReplace = std::numeric_limits<double>::infinity();
    double minBoth = std::numeric_limits<double>::infinity();
    size_t bytesBeforeReplace = 0;
    size_t bytesAfterReplace = 0;

    for ( int r = 0; r < nRepetitions; ++r ) {
        {
            deflate::markerPacking::PackedChunks<Packed> packed;
            const auto tAppend = now();
            packed.append( buffer.data(), buffer.size() );
            minAppend = std::min( minAppend, duration( tAppend, now() ) );
            bytesBeforeReplace = packed.sizeInBytes();

            const auto tReplace = now();
            packed.replace( window.data(), window.size() );
            minReplace = std::min( minReplace, duration( tReplace, now() ) );
            bytesAfterReplace = packed.sizeInBytes();

            if ( !packed.equals( expected ) ) {
                throw std::runtime_error( std::string( label ) + " result differs from the reference!" );
            }
        }
        {
            deflate::markerPacking::PackedChunks<Packed> packed;
            const auto tBoth = now();
            packed.append( buffer.data(), buffer.size() );
            packed.replace( window.data(), window.size() );
            minBoth = std::min( minBoth, duration( tBoth, now() ) );
        }
    }

    const auto inputBytes = static_cast<double>( buffer.size() ) * 2;
    const auto logicalBytes = static_cast<double>( buffer.size() );
    std::cout << "  " << std::setw( 16 ) << label
              << ": append " << std::setw( 8 ) << inputBytes / 1e6 / minAppend << " MB/s"
              << ", replace " << std::setw( 8 ) << inputBytes / 1e6 / minReplace << " MB/s"
              << ", both " << std::setw( 8 ) << inputBytes / 1e6 / minBoth << " MB/s"
              << ", marker storage " << ( bytesBeforeReplace * 100.0 / logicalBytes ) << "%"
              << " -> " << ( bytesAfterReplace * 100.0 / logicalBytes ) << "% of logical\n";
}


void
benchmarkPackedSchemes( const std::vector<std::uint16_t>& buffer,
                        const std::vector<std::uint8_t>&  window,
                        std::string_view                  name )
{
    auto referenceBuffer = buffer;
    replaceInPlace( referenceBuffer, window );
    std::vector<std::uint8_t> expected( buffer.size() );
    std::memcpy( expected.data(), referenceBuffer.data(), expected.size() );

    std::cout << "\n[" << name << "] packed marker formats:\n";
    measurePackedFormat<deflate::markerPacking::PackedMarkerData<
                            deflate::markerPacking::Compaction::PSHUFB> >(
        buffer, expected, window, "split8 pshufb" );
    measurePackedFormat<deflate::markerPacking::PackedMarkerData<
                            deflate::markerPacking::Compaction::PEXT> >(
        buffer, expected, window, "split8 pext" );
    measurePackedFormat<deflate::markerPacking::ArenaMarkerData<
                            deflate::markerPacking::Compaction::PSHUFB> >(
        buffer, expected, window, "arena pshufb" );
    measurePackedFormat<deflate::markerPacking::BatchedMarkerData>(
        buffer, expected, window, "batched32" );
}


void
benchmarkReplaceMarkersStrategies( const std::vector<std::uint16_t>& buffer,
                                   const std::vector<std::uint8_t>&  window )
{
    std::cout << "\n[DecodedData::replaceMarkers strategies] branchy MapMarkers -> 64 KiB LUT:\n";
    for ( const auto size : { 1_Ki, 2_Ki, 3_Ki, 4_Ki, 6_Ki, 8_Ki, 10_Ki, 12_Ki, 14_Ki, 16_Ki,
                              20_Ki, 24_Ki, 28_Ki, 32_Ki, 64_Ki, 128_Ki, 256_Ki } ) {
        const std::vector<std::uint16_t> input( buffer.begin(), buffer.begin() + size );
        deflate::DecodedDataView view;
        view.dataWithMarkers[0] = VectorView<std::uint16_t>( input.data(), input.size() );

        double mapTime = std::numeric_limits<double>::infinity();
        double lutTime = std::numeric_limits<double>::infinity();
        for ( int r = 0; r < 20; ++r ) {
            deflate::DecodedData data;
            data.append( view );
            const auto t0 = now();
            data.replaceMarkers( { window.data(), window.size() }, std::numeric_limits<size_t>::max() );
            mapTime = std::min( mapTime, duration( t0, now() ) );
        }
        for ( int r = 0; r < 20; ++r ) {
            deflate::DecodedData data;
            data.append( view );
            const auto t0 = now();
            data.replaceMarkers( { window.data(), window.size() }, 0 );
            lutTime = std::min( lutTime, duration( t0, now() ) );
        }
        std::cout << "  " << std::setw( 3 ) << size / 1024 << "K: " << std::setw( 7 ) << mapTime * 1e6 << " us -> "
                  << std::setw( 7 ) << lutTime * 1e6 << " us (" << lutTime / mapTime << "x)\n";
    }
}


int
main()
{
    const auto buffer = createRandomBuffer( 128_Mi );
    const auto bufferAlternativeFormat = createRandomBufferAlternativeFormat( 128_Mi );
    const auto window = createRandomWindow( 32_Ki );

    const auto productionLut = createLut( window );
    namespace mr = simd::markerReplacement;
    measureProductionKernel( "simd::portable", buffer, window, productionLut, mr::replaceInPlacePortable );
    measureProductionKernel( "simd::portable+restrict-lut", buffer, window, productionLut,
                             replaceInPlacePortableRestrictLUT );
#if LIBRAPIDARCHIVE_COMPILE_X86_64_SIMD_KERNELS
    measureProductionKernel( "simd::sse2", buffer, window, productionLut, mr::replaceInPlaceSSE2 );
    if ( __builtin_cpu_supports( "avx2" ) ) {
        measureProductionKernel( "simd::avx2", buffer, window, productionLut, mr::replaceInPlaceAVX2 );
    }
    if ( __builtin_cpu_supports( "avx512bw" ) ) {
        measureProductionKernel( "simd::avx512", buffer, window, productionLut, mr::replaceInPlaceAVX512 );
    }
#endif
#if LIBRAPIDARCHIVE_COMPILE_NEON_KERNELS
    measureProductionKernel( "simd::neon", buffer, window, productionLut, mr::replaceInPlaceNEON );
#endif
    measureProductionKernel( "simd::dispatcher", buffer, window, productionLut, mr::replaceInPlace );

    std::cout << "[replaceInPlace                               ] ";
    measureByteComparison( buffer, window, replaceInPlace, replaceInPlace );
    std::cout << "[replaceInPlace2                              ] ";
    measureByteComparison( buffer, window, replaceInPlace2, replaceInPlace );
    std::cout << "[DecodedData::replaceMarkers                  ] ";
    benchmarkDecodedData( buffer, window, 0 );
    std::cout << "[DecodedData::replaceMarkers (MapMarkers)     ] ";
    benchmarkDecodedData( buffer, window, std::numeric_limits<size_t>::max() );
    std::cout << "[replaceInPlaceAlternativeFormat              ] ";
    measureByteComparison( bufferAlternativeFormat, window, replaceInPlaceAlternativeFormat,
                           replaceInPlaceAlternativeFormat );
    std::cout << "[replaceInPlaceTransformAlternativeFormat     ] ";
    measureByteComparison( bufferAlternativeFormat, window, replaceInPlaceTransformAlternativeFormat,
                           replaceInPlaceAlternativeFormat );
    std::cout << "[replaceInPlaceHalfWindowAlternativeFormat    ] ";
    measureByteComparison( bufferAlternativeFormat, window, replaceInPlaceHalfWindowAlternativeFormat,
                           replaceInPlaceAlternativeFormat );
    std::cout << "[replaceInPlaceExtendedWindowAlternativeFormat] ";
    measureByteComparison( bufferAlternativeFormat, window, replaceInPlaceExtendedWindowAlternativeFormat,
                           replaceInPlaceAlternativeFormat );

    std::cout << "\n";
    std::cout << "[onlyCompactBufferInPlace             ] ";
    measureByteComparison( bufferAlternativeFormat, window, onlyCompactBufferInPlace, compactBuffer );
    std::cout << "[onlyCompactBufferWithIntermediary    ] ";
    measureByteComparison( bufferAlternativeFormat, window, onlyCompactBufferWithIntermediary, compactBuffer );
    std::cout << "[onlyCompactBufferWithIntermediary2   ] ";
    measureByteComparison( bufferAlternativeFormat, window, onlyCompactBufferWithIntermediary2, compactBuffer );
    std::cout << "[onlyCompactBufferWithIntermediarySwap] ";
    measureByteComparison( bufferAlternativeFormat, window, onlyCompactBufferWithIntermediarySwap, compactBuffer );
    std::cout << "[onlyCompactBufferInPlaceCopy         ] ";
    measureByteComparison( bufferAlternativeFormat, window, onlyCompactBufferInPlaceCopy, compactBuffer );

    const auto srrLikeBuffer = createRunBuffer( 64_Mi, 4, 12, 16, 48 );
    benchmarkReplacementKernels( srrLikeBuffer, window, "SRR-like model, ~20% markers" );
    const auto ctuLikeBuffer = createRunBuffer( 64_Mi, 32, 128, 32, 192 );
    benchmarkReplacementKernels( ctuLikeBuffer, window, "CTU-like model, long runs" );
    const auto ctu12Buffer = createRunBuffer( 64_Mi, 32, 96, 240, 560 );
    benchmarkReplacementKernels( ctu12Buffer, window, "CTU-13-like, ~14% markers" );
    const auto silesia30Buffer = createRunBuffer( 64_Mi, 16, 40, 48, 112 );
    benchmarkReplacementKernels( silesia30Buffer, window, "Silesia-like, ~28% markers" );
    const auto sparseBuffer = createRunBuffer( 64_Mi, 4, 8, 64, 128 );
    benchmarkReplacementKernels( sparseBuffer, window, "sparse model, ~6% markers" );
    benchmarkReplacementKernels( buffer, window, "dense model, ~50% markers" );

    std::cout << "\n[DecodedData append + replace halves]\n";
    benchmarkAppendAndReplace( srrLikeBuffer, window, "SRR-like" );
    benchmarkAppendAndReplace( ctuLikeBuffer, window, "CTU-like" );
    benchmarkAppendAndReplace( ctu12Buffer, window, "CTU-13-like" );
    benchmarkAppendAndReplace( silesia30Buffer, window, "Silesia-like" );
    benchmarkAppendAndReplace( sparseBuffer, window, "sparse" );
    benchmarkAppendAndReplace( buffer, window, "dense" );

    const auto fragmented12 = createFragmentedBuffer( 64_Mi, 8 );
    const auto fragmented50 = createFragmentedBuffer( 64_Mi, 2 );
    benchmarkPackedSchemes( ctu12Buffer, window, "CTU-13-like model" );
    benchmarkPackedSchemes( silesia30Buffer, window, "Silesia-like model" );
    benchmarkPackedSchemes( ctuLikeBuffer, window, "CTU-like model" );
    benchmarkPackedSchemes( srrLikeBuffer, window, "SRR-like model" );
    benchmarkPackedSchemes( sparseBuffer, window, "sparse model" );
    benchmarkPackedSchemes( buffer, window, "dense model" );
    benchmarkPackedSchemes( fragmented12, window, "fragmented 12.5%" );
    benchmarkPackedSchemes( fragmented50, window, "fragmented 50%" );

    benchmarkReplaceMarkersStrategies( buffer, window );

    return 0;
}


/**
# Ryzen 3900X, Clang 20

[simd::portable                               ] 268435456 B in 0.0521925 s -> 5143.18 MB/s, 66106853 markers
[simd::portable+restrict-lut                  ] 268435456 B in 0.0523014 s -> 5132.48 MB/s, 66106853 markers
[simd::avx2                                   ] 268435456 B in 0.0556707 s -> 4821.84 MB/s, 66106853 markers
[simd::sse2                                   ] 268435456 B in 0.0585175 s -> 4587.27 MB/s, 66106853 markers
[simd::dispatcher                             ] 268435456 B in 0.0556425 s -> 4824.29 MB/s, 66106853 markers
[replaceInPlace                               ] 268435456 B in 0.136997 s -> 1959.43 MB/s, 66106853 markers
[replaceInPlace2                              ] 268435456 B in 0.135764 s -> 1977.22 MB/s, 66106853 markers
[DecodedData::replaceMarkers                  ] 268435456 B in 0.0553438 s -> 4850.33 MB/s, 66106853 markers
[DecodedData::replaceMarkers (MapMarkers)     ] 268435456 B in 0.101137 s -> 2654.18 MB/s, 66106853 markers
[replaceInPlaceAlternativeFormat              ] 268435456 B in 0.125324 s -> 2141.93 MB/s, 66106882 markers
[replaceInPlaceTransformAlternativeFormat     ] 268435456 B in 0.108184 s -> 2481.28 MB/s, 66106882 markers
[replaceInPlaceHalfWindowAlternativeFormat    ] 268435456 B in 0.203352 s -> 1320.05 MB/s, 66106882 markers
[replaceInPlaceExtendedWindowAlternativeFormat] 268435456 B in 0.083329 s -> 3221.39 MB/s, 66106882 markers

[onlyCompactBufferInPlace             ] 268435456 B in 0.0709213 s -> 3784.98 MB/s, 66106882 markers
[onlyCompactBufferWithIntermediary    ] 268435456 B in 0.104541 s -> 2567.75 MB/s, 66106882 markers
[onlyCompactBufferWithIntermediary2   ] 268435456 B in 0.113095 s -> 2373.54 MB/s, 66106882 markers
[onlyCompactBufferWithIntermediarySwap] 268435456 B in 0.163316 s -> 1643.66 MB/s, 66106882 markers
[onlyCompactBufferInPlaceCopy         ] 268435456 B in 0.0694693 s -> 3864.09 MB/s, 66106882 markers

[SRR-like model, ~20% markers] 19.9977% marker symbols:
       portable: 5433.54 MB/s
         64-bit: 3894.38 MB/s
  64-bit groups: 3727.83 MB/s
           sse2: 4980.56 MB/s
           avx2: 4882 MB/s
      avx2 runs: 1739.87 MB/s
   avx2 groups8: 5143.19 MB/s
    avx2 groups: 4165.65 MB/s
     avx2 shave: 2293.77 MB/s
        dynamic: 4880.19 MB/s

[CTU-like model, long runs] 41.6288% marker symbols:
       portable: 5186.68 MB/s
         64-bit: 5031.56 MB/s
  64-bit groups: 5140.11 MB/s
           sse2: 6354.34 MB/s
           avx2: 6369.85 MB/s
      avx2 runs: 2622.11 MB/s
   avx2 groups8: 6482.03 MB/s
    avx2 groups: 6478.23 MB/s
     avx2 shave: 4109.82 MB/s
        dynamic: 6383.31 MB/s

[sparse model, ~6% markers] 5.88409% marker symbols:
       portable: 5155.23 MB/s
         64-bit: 5810.22 MB/s
  64-bit groups: 5047.78 MB/s
           sse2: 8756.49 MB/s
           avx2: 9435.63 MB/s
      avx2 runs: 2467.6 MB/s
   avx2 groups8: 9290.69 MB/s
    avx2 groups: 8290.56 MB/s
     avx2 shave: 5184.95 MB/s
        dynamic: 9307.36 MB/s

[dense model, ~50% markers] 49.2534% marker symbols:
       portable: 5435.9 MB/s
         64-bit: 4137.01 MB/s
  64-bit groups: 4148.24 MB/s
           sse2: 4612.4 MB/s
           avx2: 4829.79 MB/s
      avx2 runs: 1994.26 MB/s
   avx2 groups8: 4961.26 MB/s
    avx2 groups: 4538.87 MB/s
     avx2 shave: 2498.75 MB/s
        dynamic: 4836.48 MB/s

[DecodedData::replaceMarkers strategies] branchy MapMarkers -> 64 KiB LUT:
    1K:    0.69 us ->    1.14 us (1.65217x)
    2K:    1.39 us ->    1.42 us (1.02158x)
    3K:    2.08 us ->    1.72 us (0.826923x)
    4K:    2.75 us ->    2.01 us (0.730909x)
    6K:    4.29 us ->    2.57 us (0.599068x)
    8K:    5.73 us ->    3.14 us (0.547993x)
   10K:    7.18 us ->    3.68 us (0.512535x)
   12K:    8.67 us ->    4.28 us (0.493656x)
   14K:   10.24 us ->    4.85 us (0.473633x)
   16K:   11.74 us ->    5.42 us (0.46167x)
   20K:   14.68 us ->    6.52 us (0.444142x)
   24K:   17.48 us ->    7.63 us (0.436499x)
   28K:   20.51 us ->    8.74 us (0.426134x)
   32K:   23.66 us ->    9.91 us (0.41885x)
   64K:   47.92 us ->   19.23 us (0.401294x)
  128K:    95.1 us ->   39.75 us (0.417981x)
  256K:   194.8 us ->  90.691 us (0.46556x)


# Ryzen 3900X, GCC 14

[simd::portable                               ] 268435456 B in 0.0462987 s -> 5797.9 MB/s, 66106853 markers
[simd::portable+restrict-lut                  ] 268435456 B in 0.0457138 s -> 5872.08 MB/s, 66106853 markers
[simd::avx2                                   ] 268435456 B in 0.0486269 s -> 5520.31 MB/s, 66106853 markers
[simd::sse2                                   ] 268435456 B in 0.0489036 s -> 5489.08 MB/s, 66106853 markers
[simd::dispatcher                             ] 268435456 B in 0.0493942 s -> 5434.55 MB/s, 66106853 markers
[replaceInPlace                               ] 268435456 B in 0.124198 s -> 2161.34 MB/s, 66106853 markers
[replaceInPlace2                              ] 268435456 B in 0.129331 s -> 2075.58 MB/s, 66106853 markers
[DecodedData::replaceMarkers                  ] 268435456 B in 0.0461208 s -> 5820.27 MB/s, 66106853 markers
[DecodedData::replaceMarkers (MapMarkers)     ] 268435456 B in 0.102752 s -> 2612.46 MB/s, 66106853 markers
[replaceInPlaceAlternativeFormat              ] 268435456 B in 0.123272 s -> 2177.59 MB/s, 66106882 markers
[replaceInPlaceTransformAlternativeFormat     ] 268435456 B in 0.127993 s -> 2097.26 MB/s, 66106882 markers
[replaceInPlaceHalfWindowAlternativeFormat    ] 268435456 B in 0.168809 s -> 1590.18 MB/s, 66106882 markers
[replaceInPlaceExtendedWindowAlternativeFormat] 268435456 B in 0.0812524 s -> 3303.72 MB/s, 66106882 markers

[onlyCompactBufferInPlace             ] 268435456 B in 0.0634342 s -> 4231.71 MB/s, 66106882 markers
[onlyCompactBufferWithIntermediary    ] 268435456 B in 0.103135 s -> 2602.75 MB/s, 66106882 markers
[onlyCompactBufferWithIntermediary2   ] 268435456 B in 0.133246 s -> 2014.58 MB/s, 66106882 markers
[onlyCompactBufferWithIntermediarySwap] 268435456 B in 0.161365 s -> 1663.53 MB/s, 66106882 markers
[onlyCompactBufferInPlaceCopy         ] 268435456 B in 0.0609543 s -> 4403.88 MB/s, 66106882 markers

[SRR-like model, ~20% markers] 19.9977% marker symbols:
       portable: 5939.04 MB/s
         64-bit: 3995.5 MB/s
  64-bit groups: 4113.35 MB/s
           sse2: 5385.93 MB/s
           avx2: 5185.96 MB/s
      avx2 runs: 1566.28 MB/s
   avx2 groups8: 5227.5 MB/s
    avx2 groups: 4142.66 MB/s
     avx2 shave: 2532.56 MB/s
        dynamic: 5385.15 MB/s

[CTU-like model, long runs] 41.6288% marker symbols:
       portable: 5680.27 MB/s
         64-bit: 6078.05 MB/s
  64-bit groups: 5659.74 MB/s
           sse2: 7577.19 MB/s
           avx2: 7692.8 MB/s
      avx2 runs: 2922.82 MB/s
   avx2 groups8: 7653.55 MB/s
    avx2 groups: 7827.08 MB/s
     avx2 shave: 3959.87 MB/s
        dynamic: 8028.43 MB/s

[sparse model, ~6% markers] 5.88409% marker symbols:
       portable: 5676.97 MB/s
         64-bit: 6117.61 MB/s
  64-bit groups: 5731.45 MB/s
           sse2: 9490.15 MB/s
           avx2: 9911.97 MB/s
      avx2 runs: 2547.73 MB/s
   avx2 groups8: 9358.46 MB/s
    avx2 groups: 9191.93 MB/s
     avx2 shave: 6198.44 MB/s
        dynamic: 10145.5 MB/s

[dense model, ~50% markers] 49.2534% marker symbols:
       portable: 5632.17 MB/s
         64-bit: 4445.06 MB/s
  64-bit groups: 4636.32 MB/s
           sse2: 5481.35 MB/s
           avx2: 5738.14 MB/s
      avx2 runs: 2255.38 MB/s
   avx2 groups8: 5831.83 MB/s
    avx2 groups: 5395.32 MB/s
     avx2 shave: 2768.83 MB/s
        dynamic: 5526.38 MB/s

[DecodedData::replaceMarkers strategies] branchy MapMarkers -> 64 KiB LUT:
    1K:     1.4 us ->    1.15 us (0.821429x)
    2K:    2.78 us ->     1.4 us (0.503597x)
    3K:    4.07 us ->    1.63 us (0.400491x)
    4K:    5.45 us ->    1.87 us (0.343119x)
    6K:    8.12 us ->    2.31 us (0.284483x)
    8K:   10.76 us ->    2.76 us (0.256506x)
   10K:   13.43 us ->    3.17 us (0.236039x)
   12K:   16.02 us ->    3.62 us (0.225968x)
   14K:   18.69 us ->    4.09 us (0.218834x)
   16K:   21.35 us ->    4.54 us (0.212646x)
   20K:   26.45 us ->    5.36 us (0.202647x)
   24K:   31.71 us ->    6.26 us (0.197414x)
   28K:   37.29 us ->    7.14 us (0.191472x)
   32K:   42.85 us ->    8.06 us (0.188098x)
   64K:   85.34 us ->  15.361 us (0.179998x)
  128K:  133.27 us ->   31.71 us (0.237938x)
  256K: 265.172 us ->   77.78 us (0.293319x)

*/
