#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <utility>

#include <core/common.hpp>

#ifdef LIBRAPIDARCHIVE_WITH_ISAL
    #include <crc.h>
#endif


namespace rapidgzip
{
/* CRC32 according to RFC 1952 */

/* Size: 1 KiB */
using CRC32LookupTable = std::array<uint32_t, 256>;


static constexpr uint32_t CRC32_GENERATOR_POLYNOMIAL{ 0xEDB88320U };


[[nodiscard]] consteval CRC32LookupTable
createCRC32LookupTable() noexcept
{
    CRC32LookupTable table{};
    for ( uint32_t n = 0; n < table.size(); ++n ) {
        auto c = static_cast<unsigned long int>( n );
        for ( int j = 0; j < 8; ++j ) {
            if ( ( c & 1UL ) != 0 ) {
                c = CRC32_GENERATOR_POLYNOMIAL ^ ( c >> 1U );
            } else {
                c >>= 1U;
            }
        }
        table[n] = c;
    }
    return table;
}


static constexpr int CRC32_LOOKUP_TABLE_SIZE = 256;

/* a small lookup table: raw data -> CRC32 value to speed up CRC calculation */
alignas( 64 ) constexpr static CRC32LookupTable CRC32_TABLE = createCRC32LookupTable();

[[nodiscard]] constexpr uint32_t
updateCRC32( uint32_t crc,
             uint8_t  data ) noexcept
{
    return ( crc >> 8U ) ^ CRC32_TABLE[( crc ^ data ) & 0xFFU];
}


static constexpr size_t MAX_CRC32_SLICE_SIZE = 64;

/**
 * @see https://ieeexplore.ieee.org/document/4531728
 * @see https://create.stephan-brumme.com/crc32/#slicing-by-16-overview
 * @note LUT[n + 1] contains the CRC32 of a byte steam consisting of n zero-bytes.
 * Size: 64 * 256 * 32 bit = 64 KiB
 */
alignas( 64 ) static constexpr std::array<CRC32LookupTable, MAX_CRC32_SLICE_SIZE> CRC32_SLICE_BY_N_LUT =
    [] ()
    {
        std::array<CRC32LookupTable, MAX_CRC32_SLICE_SIZE> lut{};
        lut[0] = CRC32_TABLE;
        for ( size_t i = 0; i < lut[0].size(); ++i ) {
            for ( size_t j = 1; j < lut.size(); ++j ) {
                lut[j][i] = updateCRC32( lut[j - 1][i], 0 );
            }
        }
        return lut;
    }();


template<unsigned int SLICE_SIZE>
[[nodiscard]] uint32_t
crc32SliceByN( uint32_t    crc,
               const char* data,
               size_t      size )
{
    static_assert( SLICE_SIZE % 4 == 0, "Chunk size must be divisible by 4 because of the loop unrolling." );
    static_assert( SLICE_SIZE > 0, "Chunk size must not be 0." );
    static_assert( SLICE_SIZE <= MAX_CRC32_SLICE_SIZE, "Chunk size must not exceed the lookup table size." );

    constexpr const auto& LUT = CRC32_SLICE_BY_N_LUT;
    /* Unrolling by 8 increases speed from 4 GB/s to 4.5 GB/s (+12.5%).
     * Might be CPU-dependent (instruction cache size, ...). */
#if defined( __GNUC__ ) || defined( __clang__ )
    #pragma GCC unroll 8
#endif
    for ( size_t i = 0; i + SLICE_SIZE <= size; i += SLICE_SIZE ) {
        /* The chunks are serialized in little-endian order, independent of the host byte order. */
        crc ^= loadUnaligned<uint32_t>( data + i );

        alignas( 64 ) std::array<uint8_t, SLICE_SIZE> chunk{};
        if constexpr ( std::endian::native == std::endian::little ) {
            std::memcpy( chunk.data(), &crc, sizeof( uint32_t ) );
        } else {
            for ( size_t j = 0; j < sizeof( uint32_t ); ++j ) {
                chunk[j] = static_cast<uint8_t>( ( crc >> ( 8U * j ) ) & 0xFFU );
            }
        }
        std::memcpy( chunk.data() + sizeof( uint32_t ),
                     data + i + sizeof( uint32_t ),
                     SLICE_SIZE - sizeof( uint32_t ) );

        uint32_t result = 0;
        /* Has no effect. I assume it is automatically unrolled with -O3 even without this. */
    #if defined( __GNUC__ ) || defined( __clang__ )
        #pragma GCC unroll 16
    #endif
        for ( size_t j = 0; j < SLICE_SIZE; ++j ) {
            result ^= LUT[j][chunk[SLICE_SIZE - 1 - j]];
        }
        crc = result;
    }

    for ( size_t i = size - ( size % SLICE_SIZE ); i < size; ++i ) {
        crc = updateCRC32( crc, data[i] );
    }

    return crc;
}


#if LIBRAPIDARCHIVE_COMPILE_X86_64_SIMD_KERNELS

/**
 * Folded CRC32 using PCLMULQDQ. Based on Intel's "Fast CRC Computation for Generic Polynomials Using PCLMULQDQ".
 * @see https://www.intel.com/content/dam/www/public/us/en/documents/white-papers/
 *      fast-crc-computation-generic-polynomials-pclmulqdq-paper.pdf
 */
[[nodiscard]] inline __attribute__( ( target( "pclmul,ssse3,sse4.1" ) ) ) uint32_t
crc32PCLMulImpl( uint32_t    crc,
                 const char* data,
                 size_t      size )
{
    const auto* source = reinterpret_cast<const uint8_t*>( data );

    for ( ; ( size > 0 ) && ( ( reinterpret_cast<uintptr_t>( source ) & 15U ) != 0 ); ++source, --size ) {
        crc = ~updateCRC32( ~crc, *source );
    }

    if ( size < 16 ) {
        for ( ; size > 0; ++source, --size ) {
            crc = ~updateCRC32( ~crc, *source );
        }
        return crc;
    }

    const auto xor3 =
        [] ( const __m128i a, const __m128i b, const __m128i c ) { return _mm_xor_si128( _mm_xor_si128( a, b ), c ); };

    const auto fold4 = _mm_set_epi32( 0x00000001, 0x54442bd4, 0x00000001, 0xc6e41596 );

    auto crc0 = _mm_cvtsi32_si128( 0x9db42487 );
    auto crc1 = _mm_setzero_si128();
    auto crc2 = _mm_setzero_si128();
    auto crc3 = _mm_setzero_si128();

    if ( crc != 0 ) {
        size -= 16;
        const auto block = _mm_load_si128( reinterpret_cast<const __m128i*>( source ) );
        source += 16;

        const auto low = _mm_clmulepi64_si128( crc0, fold4, 0x01 );
        const auto high = _mm_clmulepi64_si128( crc0, fold4, 0x10 );
        crc0 = crc1;
        crc1 = crc2;
        crc2 = crc3;
        crc3 = _mm_xor_si128( low, high );
        crc3 = xor3( crc3, block, _mm_cvtsi32_si128( static_cast<int>( crc ) ) );
    }

    for ( ; size >= 64; size -= 64, source += 64 ) {
        const auto block0 = _mm_load_si128( reinterpret_cast<const __m128i*>( source ) );
        const auto block1 = _mm_load_si128( reinterpret_cast<const __m128i*>( source ) + 1 );
        const auto block2 = _mm_load_si128( reinterpret_cast<const __m128i*>( source ) + 2 );
        const auto block3 = _mm_load_si128( reinterpret_cast<const __m128i*>( source ) + 3 );

        const auto low0 = _mm_clmulepi64_si128( crc0, fold4, 0x01 );
        const auto high0 = _mm_clmulepi64_si128( crc0, fold4, 0x10 );
        const auto low1 = _mm_clmulepi64_si128( crc1, fold4, 0x01 );
        const auto high1 = _mm_clmulepi64_si128( crc1, fold4, 0x10 );
        const auto low2 = _mm_clmulepi64_si128( crc2, fold4, 0x01 );
        const auto high2 = _mm_clmulepi64_si128( crc2, fold4, 0x10 );
        const auto low3 = _mm_clmulepi64_si128( crc3, fold4, 0x01 );
        const auto high3 = _mm_clmulepi64_si128( crc3, fold4, 0x10 );

        crc0 = _mm_xor_si128( _mm_xor_si128( low0, high0 ), block0 );
        crc1 = _mm_xor_si128( _mm_xor_si128( low1, high1 ), block1 );
        crc2 = _mm_xor_si128( _mm_xor_si128( low2, high2 ), block2 );
        crc3 = _mm_xor_si128( _mm_xor_si128( low3, high3 ), block3 );
    }

    if ( size >= 48 ) {
        size -= 48;
        const auto block0 = _mm_load_si128( reinterpret_cast<const __m128i*>( source ) );
        const auto block1 = _mm_load_si128( reinterpret_cast<const __m128i*>( source ) + 1 );
        const auto block2 = _mm_load_si128( reinterpret_cast<const __m128i*>( source ) + 2 );
        source += 48;

        const auto low0 = _mm_clmulepi64_si128( crc0, fold4, 0x01 );
        const auto high0 = _mm_clmulepi64_si128( crc0, fold4, 0x10 );
        const auto low1 = _mm_clmulepi64_si128( crc1, fold4, 0x01 );
        const auto high1 = _mm_clmulepi64_si128( crc1, fold4, 0x10 );
        const auto low2 = _mm_clmulepi64_si128( crc2, fold4, 0x01 );
        const auto high2 = _mm_clmulepi64_si128( crc2, fold4, 0x10 );

        crc0 = crc3;
        crc1 = _mm_xor_si128( _mm_xor_si128( low0, high0 ), block0 );
        crc2 = _mm_xor_si128( _mm_xor_si128( low1, high1 ), block1 );
        crc3 = _mm_xor_si128( _mm_xor_si128( low2, high2 ), block2 );
    } else if ( size >= 32 ) {
        size -= 32;
        const auto block0 = _mm_load_si128( reinterpret_cast<const __m128i*>( source ) );
        const auto block1 = _mm_load_si128( reinterpret_cast<const __m128i*>( source ) + 1 );
        source += 32;

        const auto low0 = _mm_clmulepi64_si128( crc0, fold4, 0x01 );
        const auto high0 = _mm_clmulepi64_si128( crc0, fold4, 0x10 );
        const auto low1 = _mm_clmulepi64_si128( crc1, fold4, 0x01 );
        const auto high1 = _mm_clmulepi64_si128( crc1, fold4, 0x10 );

        crc0 = crc2;
        crc1 = crc3;
        crc2 = _mm_xor_si128( _mm_xor_si128( low0, high0 ), block0 );
        crc3 = _mm_xor_si128( _mm_xor_si128( low1, high1 ), block1 );
    } else if ( size >= 16 ) {
        size -= 16;
        const auto block0 = _mm_load_si128( reinterpret_cast<const __m128i*>( source ) );
        source += 16;

        const auto low0 = _mm_clmulepi64_si128( crc0, fold4, 0x01 );
        const auto high0 = _mm_clmulepi64_si128( crc0, fold4, 0x10 );
        crc0 = crc1;
        crc1 = crc2;
        crc2 = crc3;
        crc3 = _mm_xor_si128( _mm_xor_si128( low0, high0 ), block0 );
    }

    const auto k12 = _mm_set_epi32( 0x00000001, 0x751997d0, 0x00000000, static_cast<int>( 0xccaa009e ) );
    const auto barrett = _mm_set_epi32( 0x00000001, static_cast<int>( 0xdb710640 ),
                                        static_cast<int>( 0xb4e5b025 ), static_cast<int>( 0xf7011641 ) );

    const auto low0 = _mm_clmulepi64_si128( crc0, k12, 0x01 );
    const auto high0 = _mm_clmulepi64_si128( crc0, k12, 0x10 );
    crc1 = xor3( crc1, low0, high0 );

    const auto low1 = _mm_clmulepi64_si128( crc1, k12, 0x01 );
    const auto high1 = _mm_clmulepi64_si128( crc1, k12, 0x10 );
    crc2 = xor3( crc2, low1, high1 );

    const auto low2 = _mm_clmulepi64_si128( crc2, k12, 0x01 );
    const auto high2 = _mm_clmulepi64_si128( crc2, k12, 0x10 );
    crc3 = xor3( crc3, low2, high2 );

    if ( size > 0 ) {
        const auto mask = _mm_set1_epi32( static_cast<int>( 0x80808080 ) );
        const auto sequence = _mm_setr_epi8( 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 );

        const auto shiftLeft = _mm_add_epi8( sequence, _mm_set1_epi8( static_cast<char>( size ) - 16 ) );
        const auto shiftRight = _mm_xor_si128( shiftLeft, mask );

        const auto overflow = _mm_shuffle_epi8( crc3, shiftLeft );
        crc3 = _mm_shuffle_epi8( crc3, shiftRight );

        auto partial = _mm_setzero_si128();
        std::memcpy( &partial, source, size );
        crc3 = _mm_xor_si128( crc3, _mm_shuffle_epi8( partial, shiftLeft ) );

        const auto overflowLow = _mm_clmulepi64_si128( overflow, k12, 0x01 );
        const auto overflowHigh = _mm_clmulepi64_si128( overflow, k12, 0x10 );
        crc3 = xor3( crc3, overflowLow, overflowHigh );
    }

    auto folded = _mm_clmulepi64_si128( crc3, barrett, 0x00 );
    auto reduced = _mm_clmulepi64_si128( folded, barrett, 0x10 );
    reduced = _mm_blend_epi16( reduced, _mm_setzero_si128(), 0xcf );
    folded = _mm_xor_si128( reduced, crc3 );

    const auto quotient = _mm_clmulepi64_si128( folded, barrett, 0x01 );
    const auto remainder = _mm_clmulepi64_si128( quotient, barrett, 0x10 );
    return ~static_cast<uint32_t>( _mm_extract_epi32( remainder, 2 ) );
}


[[nodiscard]] inline bool
crc32PCLMulAvailable() noexcept
{
    static const bool available =
        [] () {
            __builtin_cpu_init();
            return __builtin_cpu_supports( "pclmul" )
                   && __builtin_cpu_supports( "ssse3" )
                   && __builtin_cpu_supports( "sse4.1" );
        }();
    return available;
}

#endif  // LIBRAPIDARCHIVE_COMPILE_X86_64_SIMD_KERNELS


template<unsigned int SLICE_SIZE = 16>
[[nodiscard]] uint32_t
updateCRC32( const uint32_t    crc,
             const char* const buffer,
             const size_t      size )
{
#ifdef LIBRAPIDARCHIVE_WITH_ISAL
    return ~crc32_gzip_refl( ~crc, reinterpret_cast<const uint8_t*>( buffer ), size );
#elif LIBRAPIDARCHIVE_COMPILE_X86_64_SIMD_KERNELS
    if ( ( size >= 64 ) && crc32PCLMulAvailable() ) {
        return ~crc32PCLMulImpl( ~crc, buffer, size );
    }
    return crc32SliceByN<SLICE_SIZE>( crc, buffer, size );
#else
    return crc32SliceByN<SLICE_SIZE>( crc, buffer, size );
#endif
}


/**
 * @return a(x) multiplied (polynomial multiplication) by b(x) modulo p(x)
 *
 * Example polynomial multiplication: 1101 * 1011 (calculate with x^n and modulo coefficients).
 * (Beware that this ad-hoc notation mixes the usual multiplication of real numbers with polynomial one.
 * @verbatim
 *  1101 * 1011 % p =     |     ( 1*x^3 + 0*x^2 + 1*x^1 + 1*x^0 ) * ( 1*x^3 + 1*x^2 + 0*x^1 + 1*x^0 ) =
 *   1 * ( 1101 << 0 )    |     1 * x^3 * ( 1*x^3 + 1*x^2 + 0*x^1 + 1*x^0 )
 * + 1 * ( 1101 << 1 )    |     1 * x^2 * ( 1*x^3 + 1*x^2 + 0*x^1 + 1*x^0 )
 * + 0 * ( 1101 << 2 )    |     0 * x^1 * ( 1*x^3 + 1*x^2 + 0*x^1 + 1*x^0 )
 * + 1 * ( 1101 << 3 )    |     1 * x^0 * ( 1*x^3 + 1*x^2 + 0*x^1 + 1*x^0 )
 * @endverbatim
 * This can be derived by expanding normal polynomial multiplication. The shift by n is congruent
 * to multiplying the left factor with one of the x^n parts of the polynomial.
 * Note that, in contrast to the example, this function works on the reflected polynomial representation.
 */
[[nodiscard]] constexpr uint32_t
polynomialMultiplyModulo( const uint32_t a,
                          uint32_t       b,
                          const uint32_t p )
{
    uint32_t result = 0;
    for ( auto coefficientPosition = uint32_t( 1 ) << 31U; coefficientPosition > 0; coefficientPosition >>= 1U ) {
        if ( ( a & coefficientPosition ) != 0 ) {
            result ^= b;
        }

        const auto overflows = ( b & 1U ) != 0U;
        b >>= 1U;
        if ( overflows ) {
            b ^= p;  // When it overflows, subtract the divisor / generator polynomial to get the remainder.
        }
    }
    return result;
}


/**
 * The n-th entry in this lookup table caches the result of q(x)^(2^n) % p where q(x) = x^1 is a polynomial.
 * This aids in the computation of x^m % p(x) for arbitrary m and fixed p as given for CRC32.
 * This formula arises as a constant when expanding the CRC32 computation of two "concatenated" numbers.
 * See the comment in @ref combineCRC32.
 */
static constexpr std::array<uint32_t, 32> X2N_LUT =
    [] ()
    {
        std::array<uint32_t, 32> result{};
        result[0] = uint32_t( 1 ) << 30U;  // x^1 (reflected notation)
        for ( size_t n = 1; n < result.size(); ++n ) {
            result[n] = polynomialMultiplyModulo( result[n - 1], result[n - 1], CRC32_GENERATOR_POLYNOMIAL );
        }
        return result;
    }();


/**
 * @return x^n % p(x).
 * In order to avoid n calls to @ref polynomialMultiplyModulo, batches of such multiplication have been
 * precomputed. To cover all possible lengths, the batch size grows exponentially, i.e.,
 * x^2, x^4, x^8, x^16, x^32, ..., x^2^32 have all been precomputed and can be multiplied together
 * in a maximum of 32 calls to get the answer for x^n, e.g., x^18 = ( ( x^16 % p ) * ( x^2 % p ) ) % p.
 */
[[nodiscard]] constexpr uint32_t
xPowerModulo( uint64_t exponent )
{
    auto p = uint32_t( 1 ) << 31U;  // x^0 (reflected notation)
    for ( size_t k = 0; exponent > 0; exponent >>= 1U, k++ ) {
        if ( ( exponent & 1U ) != 0U ) {
            p = polynomialMultiplyModulo( X2N_LUT[k % X2N_LUT.size()], p, CRC32_GENERATOR_POLYNOMIAL );
        }
    }
    return p;
}


/**
 * @return The combined CRC32 given two CRC32s for two subsequent parts of a larger stream.
 */
[[nodiscard]] constexpr uint32_t
combineCRC32( uint32_t crc1,
              uint32_t crc2,
              uint64_t crc32ByteStreamLength )
{
    /**
     * @see http://www.ross.net/crc/download/crc_v3.txt
     * CRC computation is getting the remainder of polynomial division without carry (mod 2 per coefficient)
     * using bitstream as an arbitrary length dividend and the generator polynomial as divisor.
     * For gzip the generator polynomial is 0xEDB88320.
     * Note that the highest bit of the generator polynomial corresponding to x^32 is usually omitted.
     * Addition and subtraction without carry are both equivalent to xor.
     * Multiplication without carry: Consider 1101 * 1011 = ( x^3 + x^2 + x^0 ) * ( x^3 + x^2 + x^0 ) =
     *   1 * ( 1101 << 0 )
     * + 1 * ( 1101 << 1 )
     * + 0 * ( 1101 << 2 )
     * + 1 * ( 1101 << 3 )
     * I.e., for each set bit in the second factor, shift the first factor by the bit position to the left and add/xor
     * all the summands.
     * Division is similar to long division / polynomial division without carry, which means that subtraction is xor,
     * and subtraction is possible iff the minuend is larger, which is the case iff the position of the highest set bit
     * is larger (equivalent to the degree of the polynomial).
     * From the mapping to existing operations like xor and modulo, follow some of the usual mathematical properties
     * like associativity, commutativity of xor and multiplication, affinity.
     * @see https://crypto.stackexchange.com/questions/34011/why-is-crc-said-to-be-linear
     *
     * Let there be two streams (arbitrary length numbers) a and b, then the concatenation of these streams is given
     * as c = ( b << len(a) ) xor a assuming that b contains the higher significant bits.
     * b << len(a) = b * ( 1 << len(a) ).
     * crc(c) := c % p, where p is the generator polynomial and % signifies the carryless polynomial division remainder.
     * Then crc(c) = ( b * ( 1 << len(a) ) xor a ) % p = [(b % p) * (( 1 << len(a) ) % p ) ) % p] xor a % p
     *             = [crc(b) * ((1 << len(a)) % p) % p] xor crc(a)
     * This makes use of the "compatibility with multiplication" property of modular arithmetic.
     *
     * We now need to speed up computation of (1 << len(a)) % p. For that, we can cache the results of powers of
     * two and then combine those results as required. E.g., if len(a) = 129, then we can calculate it as
     * [ ( 1 << 128 ) % p ] * [ ( 1 << 1 ) % p ] % p. In this manner, the complexity is only O(log_2(len(a))).
     * Note that we only need to cache results up to the degree of the polynomial (dop) because
     * ( 1 << ( n * dop + m ) ) % p = ( 1 << ( 1 << m ) ) % p.
     * This is because of the long division and because a xor p xor p = a. (Try to do one a % p division by hand,
     * maybe start with the normal polynomial division then go over to the carryless division).
     */
    return polynomialMultiplyModulo( xPowerModulo( crc32ByteStreamLength * 8 ), crc1, CRC32_GENERATOR_POLYNOMIAL )
                                     ^ ( crc2 & 0xFFFF'FFFFU );
}


class CRC32Calculator
{
public:
    void
    setEnabled( bool enabled ) noexcept
    {
        m_enabled = enabled;
    }

    [[nodiscard]] constexpr bool
    enabled() const noexcept
    {
        return m_enabled;
    }

    void
    reset()
    {
        m_crc32 = ~uint32_t( 0 );
        m_streamSizeInBytes = 0;
    }

    [[nodiscard]] uint32_t
    crc32() const noexcept
    {
        return ~m_crc32;
    }

    [[nodiscard]] uint64_t
    streamSize() const noexcept
    {
        return m_streamSizeInBytes;
    }

    void
    update( const void* data,
            size_t      size )
    {
        if ( enabled() ) {
            m_crc32 = updateCRC32( m_crc32, reinterpret_cast<const char*>( data ), size );
            m_streamSizeInBytes += size;
        }
    }

    /**
     * Throws on error.
     */
    // NOLINTNEXTLINE(modernize-use-nodiscard)
    bool
    verify( uint32_t crc32ToCompare ) const
    {
        if ( !enabled() || ( crc32() == crc32ToCompare ) ) {
            return true;
        }

        std::stringstream message;
        message << "Mismatching CRC32 (0x" << std::hex << crc32() << " <-> stored: 0x" << crc32ToCompare << ")!";
        throw std::domain_error( std::move( message ).str() );
        return false;
    }

    void
    append( const CRC32Calculator& toAppend )
    {
        if ( m_enabled != toAppend.m_enabled ) {
            return;
        }
        m_crc32 = ~combineCRC32( crc32(), toAppend.crc32(), toAppend.streamSize() );
        m_streamSizeInBytes += toAppend.streamSize();
    }

    void
    prepend( const CRC32Calculator& toPrepend )
    {
        if ( m_enabled != toPrepend.m_enabled ) {
            return;
        }
        m_crc32 = ~combineCRC32( toPrepend.crc32(), crc32(), m_streamSizeInBytes );
        m_streamSizeInBytes += toPrepend.streamSize();
    }

protected:
    uint64_t m_streamSizeInBytes{ 0 };
    uint32_t m_crc32{ ~uint32_t( 0 ) };
    bool m_enabled{ true };
};


[[nodiscard]] inline uint32_t
crc32( const void* const buffer,
       const size_t      size )
{
    return ~updateCRC32<>( ~uint32_t( 0 ), reinterpret_cast<const char*>( buffer ), size );
}
}  // namespace rapidgzip
