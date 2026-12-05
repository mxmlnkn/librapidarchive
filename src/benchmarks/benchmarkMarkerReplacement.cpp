#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

#include <core/common.hpp>
#include <rapidgzip/DecodedData.hpp>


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

        replaced[i] = window[buffer[i]];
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


template<typename Transform>
void
measureByteComparison( const std::vector<std::uint16_t>& buffer,
                       const std::vector<std::uint8_t>&  window,
                       Transform                         transform )
{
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
    }

    std::cout << buffer.size() * 2 << " B in " << minTime << " s -> "
              << static_cast<double>( buffer.size() ) * 2 / 1e6 / minTime << " MB/s, "
              << nReplaced / nRepetitions << " markers\n";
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


void
benchmarkDecodedData( const std::vector<std::uint16_t>& buffer,
                      const std::vector<std::uint8_t>&  window,
                      const size_t                      minimumReplacementSizeForBranchlessLUT )
{
    deflate::DecodedDataView view;
    view.dataWithMarkers[0] = VectorView<std::uint16_t>( buffer.data(), buffer.size() );

    double minTime = std::numeric_limits<double>::infinity();
    size_t nReplaced = 0;
    const auto nRepetitions = 5;
    for ( int iRepetition = 0; iRepetition < nRepetitions; ++iRepetition ) {
        deflate::DecodedData data;
        data.append( view );

        const auto t0 = now();
        data.replaceMarkers( window, minimumReplacementSizeForBranchlessLUT );
        minTime = std::min( minTime, duration( t0, now() ) );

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

    std::cout << "[replaceInPlace                               ] ";
    measureByteComparison( buffer, window, replaceInPlace );
    std::cout << "[replaceInPlace2                              ] ";
    measureByteComparison( buffer, window, replaceInPlace2 );
    std::cout << "[DecodedData::replaceMarkers                  ] ";
    benchmarkDecodedData( buffer, window, 0 );
    std::cout << "[DecodedData::replaceMarkers (MapMarkers)     ] ";
    benchmarkDecodedData( buffer, window, std::numeric_limits<size_t>::max() );
    std::cout << "[replaceInPlaceAlternativeFormat              ] ";
    measureByteComparison( bufferAlternativeFormat, window, replaceInPlaceAlternativeFormat );
    std::cout << "[replaceInPlaceTransformAlternativeFormat     ] ";
    measureByteComparison( bufferAlternativeFormat, window, replaceInPlaceTransformAlternativeFormat );
    std::cout << "[replaceInPlaceHalfWindowAlternativeFormat    ] ";
    measureByteComparison( bufferAlternativeFormat, window, replaceInPlaceHalfWindowAlternativeFormat );
    std::cout << "[replaceInPlaceExtendedWindowAlternativeFormat] ";
    measureByteComparison( bufferAlternativeFormat, window, replaceInPlaceExtendedWindowAlternativeFormat );

    std::cout << "\n";
    std::cout << "[onlyCompactBufferInPlace             ] ";
    measureByteComparison( bufferAlternativeFormat, window, onlyCompactBufferInPlace );
    std::cout << "[onlyCompactBufferWithIntermediary    ] ";
    measureByteComparison( bufferAlternativeFormat, window, onlyCompactBufferWithIntermediary );
    std::cout << "[onlyCompactBufferWithIntermediary2   ] ";
    measureByteComparison( bufferAlternativeFormat, window, onlyCompactBufferWithIntermediary2 );
    std::cout << "[onlyCompactBufferWithIntermediarySwap] ";
    measureByteComparison( bufferAlternativeFormat, window, onlyCompactBufferWithIntermediarySwap );
    std::cout << "[onlyCompactBufferInPlaceCopy         ] ";
    measureByteComparison( bufferAlternativeFormat, window, onlyCompactBufferInPlaceCopy );

    benchmarkReplaceMarkersStrategies( buffer, window );

    return 0;
}


/**
# Ryzen 3900X, Clang 20

[replaceInPlace                               ] 268435456 B in 0.110165 s -> 2436.68 MB/s, 66106853 markers
[replaceInPlace2                              ] 268435456 B in 0.124201 s -> 2161.29 MB/s, 66106853 markers
[DecodedData::replaceMarkers                  ] 268435456 B in 0.0503495 s -> 5331.45 MB/s, 66106853 markers
[DecodedData::replaceMarkers (MapMarkers)     ] 268435456 B in 0.0942895 s -> 2846.93 MB/s, 66106853 markers
[replaceInPlaceAlternativeFormat              ] 268435456 B in 0.119972 s -> 2237.49 MB/s, 66106882 markers
[replaceInPlaceTransformAlternativeFormat     ] 268435456 B in 0.104869 s -> 2559.72 MB/s, 66106882 markers
[replaceInPlaceHalfWindowAlternativeFormat    ] 268435456 B in 0.194644 s -> 1379.11 MB/s, 66106882 markers
[replaceInPlaceExtendedWindowAlternativeFormat] 268435456 B in 0.0975451 s -> 2751.91 MB/s, 66106882 markers

[onlyCompactBufferInPlace             ] 268435456 B in 0.0651574 s -> 4119.8 MB/s, 66106882 markers
[onlyCompactBufferWithIntermediary    ] 268435456 B in 0.104202 s -> 2576.12 MB/s, 66106882 markers
[onlyCompactBufferWithIntermediary2   ] 268435456 B in 0.109805 s -> 2444.65 MB/s, 66106882 markers
[onlyCompactBufferWithIntermediarySwap] 268435456 B in 0.162221 s -> 1654.75 MB/s, 66106882 markers
[onlyCompactBufferInPlaceCopy         ] 268435456 B in 0.0482791 s -> 5560.08 MB/s, 66106882 markers

[DecodedData::replaceMarkers strategies] branchy MapMarkers -> 64 KiB LUT:
    1K:    0.83 us ->    1.52 us (1.83133x)
    2K:    1.66 us ->     2.1 us (1.26506x)
    3K:    2.56 us ->     2.7 us (1.05469x)
    4K:    3.39 us ->    3.29 us (0.970501x)
    6K:    5.09 us ->    4.45 us (0.874263x)
    8K:    6.82 us ->    5.62 us (0.824047x)
   10K:    8.59 us ->    6.78 us (0.78929x)
   12K:   10.36 us ->       8 us (0.772201x)
   14K:   12.25 us ->    9.17 us (0.748571x)
   16K:   14.24 us ->   10.38 us (0.728933x)
   20K:   17.86 us ->   12.72 us (0.712206x)
   24K:   21.48 us ->   15.06 us (0.701117x)
   28K:   25.08 us ->   17.65 us (0.703748x)
   32K:    29.5 us ->   20.04 us (0.679322x)
   64K:   59.26 us ->   39.13 us (0.66031x)
  128K: 119.331 us ->  76.941 us (0.64477x)
  256K: 239.591 us -> 154.151 us (0.643392x)
*/
