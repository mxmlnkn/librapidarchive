#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include <core/common.hpp>
#include <core/Statistics.hpp>
#include <core/TestHelpers.hpp>


using namespace rapidgzip;


void
testUnsignedSaturatingAddition()
{
    REQUIRE_EQUAL( saturatingAddition( 0U, 0U ), 0U );
    REQUIRE_EQUAL( saturatingAddition( 0U, 1U ), 1U );
    REQUIRE_EQUAL( saturatingAddition( 1U, 0U ), 1U );
    REQUIRE_EQUAL( saturatingAddition( 1U, 1U ), 2U );

    constexpr auto MAX = std::numeric_limits<uint64_t>::max();
    REQUIRE_EQUAL( saturatingAddition( MAX, uint64_t( 0 ) ), MAX );
    REQUIRE_EQUAL( saturatingAddition( uint64_t( 0 ), MAX ), MAX );

    REQUIRE_EQUAL( saturatingAddition( MAX, uint64_t( 1 ) ), MAX );
    REQUIRE_EQUAL( saturatingAddition( uint64_t( 1 ), MAX ), MAX );

    REQUIRE_EQUAL( saturatingAddition( MAX - 1U, uint64_t( 1 ) ), MAX );
    REQUIRE_EQUAL( saturatingAddition( uint64_t( 1 ), MAX - 1U ), MAX );

    REQUIRE_EQUAL( saturatingAddition( MAX - 1U, uint64_t( 2 ) ), MAX );
    REQUIRE_EQUAL( saturatingAddition( uint64_t( 2 ), MAX - 1U ), MAX );

    REQUIRE_EQUAL( saturatingAddition( MAX - 3U, uint64_t( 2 ) ), MAX - 1U );
    REQUIRE_EQUAL( saturatingAddition( uint64_t( 2 ), MAX - 3U ), MAX - 1U );

    REQUIRE_EQUAL( saturatingAddition( MAX, MAX ), MAX );
    REQUIRE_EQUAL( saturatingAddition( MAX - 1U, MAX - 1U ), MAX );

    REQUIRE_EQUAL( saturatingAddition( MAX, MAX - 1U ), MAX );
    REQUIRE_EQUAL( saturatingAddition( MAX - 1U, MAX - 1U ), MAX );

    /* Mixed unsigned types use their common type instead of requiring a call-site cast. */
    REQUIRE_EQUAL( saturatingAddition( uint32_t( 1 ), uint64_t( 2 ) ), uint64_t( 3 ) );
    REQUIRE_EQUAL( saturatingAddition( uint64_t( 1 ), size_t( 2 ) ), uint64_t( 3 ) );
    REQUIRE_EQUAL( saturatingAddition( MAX, size_t( 1 ) ), MAX );
}


void
testUnsignedSaturatingMultiplication()
{
    REQUIRE_EQUAL( saturatingMultiply( 0U, 0U ), 0U );
    REQUIRE_EQUAL( saturatingMultiply( 0U, 1U ), 0U );
    REQUIRE_EQUAL( saturatingMultiply( 1U, 0U ), 0U );
    REQUIRE_EQUAL( saturatingMultiply( 2U, 3U ), 6U );
    REQUIRE_EQUAL( saturatingMultiply( 3U, 2U ), 6U );

    constexpr auto MAX = std::numeric_limits<uint64_t>::max();
    REQUIRE_EQUAL( saturatingMultiply( MAX, uint64_t( 0 ) ), uint64_t( 0 ) );
    REQUIRE_EQUAL( saturatingMultiply( uint64_t( 0 ), MAX ), uint64_t( 0 ) );
    REQUIRE_EQUAL( saturatingMultiply( MAX, uint64_t( 1 ) ), MAX );
    REQUIRE_EQUAL( saturatingMultiply( uint64_t( 1 ), MAX ), MAX );

    REQUIRE_EQUAL( saturatingMultiply( MAX / 2U, uint64_t( 2 ) ), MAX - 1U );
    REQUIRE_EQUAL( saturatingMultiply( uint64_t( 2 ), MAX / 2U ), MAX - 1U );

    REQUIRE_EQUAL( saturatingMultiply( MAX / 2U + 1U, uint64_t( 2 ) ), MAX );
    REQUIRE_EQUAL( saturatingMultiply( uint64_t( 2 ), MAX / 2U + 1U ), MAX );

    REQUIRE_EQUAL( saturatingMultiply( MAX, uint64_t( 2 ) ), MAX );
    REQUIRE_EQUAL( saturatingMultiply( uint64_t( 2 ), MAX ), MAX );
    REQUIRE_EQUAL( saturatingMultiply( MAX, MAX ), MAX );

    /* Mixed unsigned types use their common type instead of requiring a call-site cast. */
    REQUIRE_EQUAL( saturatingMultiply( uint32_t( 2 ), uint64_t( 3 ) ), uint64_t( 6 ) );
    REQUIRE_EQUAL( saturatingMultiply( uint64_t( 2 ), size_t( 3 ) ), uint64_t( 6 ) );
    REQUIRE_EQUAL( saturatingMultiply( MAX, size_t( 2 ) ), MAX );
}


void
testUnsignedSaturatingSubtraction()
{
    REQUIRE_EQUAL( saturatingSubtraction( 0U, 0U ), 0U );
    REQUIRE_EQUAL( saturatingSubtraction( 1U, 0U ), 1U );
    REQUIRE_EQUAL( saturatingSubtraction( 1U, 1U ), 0U );
    REQUIRE_EQUAL( saturatingSubtraction( 2U, 1U ), 1U );
    REQUIRE_EQUAL( saturatingSubtraction( 0U, 1U ), 0U );
    REQUIRE_EQUAL( saturatingSubtraction( 0U, 2U ), 0U );

    constexpr auto MAX = std::numeric_limits<uint64_t>::max();
    REQUIRE_EQUAL( saturatingSubtraction( MAX, uint64_t( 0 ) ), MAX );
    REQUIRE_EQUAL( saturatingSubtraction( MAX, uint64_t( 1 ) ), MAX - 1U );
    REQUIRE_EQUAL( saturatingSubtraction( MAX, MAX ), uint64_t( 0 ) );
    REQUIRE_EQUAL( saturatingSubtraction( uint64_t( 0 ), MAX ), uint64_t( 0 ) );
    REQUIRE_EQUAL( saturatingSubtraction( MAX - 1U, MAX ), uint64_t( 0 ) );
    REQUIRE_EQUAL( saturatingSubtraction( MAX, MAX - 1U ), uint64_t( 1 ) );

    /* Mixed unsigned types use their common type instead of requiring a call-site cast. */
    REQUIRE_EQUAL( saturatingSubtraction( uint64_t( 3 ), uint32_t( 2 ) ), uint64_t( 1 ) );
    REQUIRE_EQUAL( saturatingSubtraction( uint64_t( 2 ), size_t( 3 ) ), uint64_t( 0 ) );
}


void
testUnsignedCheckedArithmetic()
{
    constexpr auto MAX = std::numeric_limits<uint64_t>::max();

    REQUIRE( checkedAddition( uint64_t( 1 ), uint64_t( 2 ) ) == std::optional<uint64_t>( 3 ) );
    REQUIRE( checkedAddition( uint64_t( 0 ), MAX ) == std::optional<uint64_t>( MAX ) );
    REQUIRE( checkedAddition( MAX, uint64_t( 0 ) ) == std::optional<uint64_t>( MAX ) );
    REQUIRE( !checkedAddition( MAX, uint64_t( 1 ) ).has_value() );
    REQUIRE( !checkedAddition( MAX, MAX ).has_value() );

    REQUIRE( checkedMultiply( uint64_t( 2 ), uint64_t( 3 ) ) == std::optional<uint64_t>( 6 ) );
    REQUIRE( checkedMultiply( uint64_t( 0 ), MAX ) == std::optional<uint64_t>( 0 ) );
    REQUIRE( checkedMultiply( MAX, uint64_t( 1 ) ) == std::optional<uint64_t>( MAX ) );
    REQUIRE( checkedMultiply( MAX, uint64_t( 0 ) ) == std::optional<uint64_t>( 0 ) );
    REQUIRE( checkedMultiply( MAX / 2U, uint64_t( 2 ) ) == std::optional<uint64_t>( MAX - 1U ) );
    REQUIRE( !checkedMultiply( MAX / 2U + 1U, uint64_t( 2 ) ).has_value() );
    REQUIRE( !checkedMultiply( MAX, uint64_t( 2 ) ).has_value() );
    REQUIRE( !checkedMultiply( MAX, MAX ).has_value() );
}


void
testSignedSaturatingAddition()
{
    REQUIRE_EQUAL( saturatingAddition( 0, 0 ), 0 );
    REQUIRE_EQUAL( saturatingAddition( 0, 1 ), 1 );
    REQUIRE_EQUAL( saturatingAddition( 1, 0 ), 1 );
    REQUIRE_EQUAL( saturatingAddition( 1, 1 ), 2 );

    REQUIRE_EQUAL( saturatingAddition( 0, -1 ), -1 );
    REQUIRE_EQUAL( saturatingAddition( -1, 0 ), -1 );
    REQUIRE_EQUAL( saturatingAddition( -2, 1 ), -1 );
    REQUIRE_EQUAL( saturatingAddition( 1, -2 ), -1 );
    REQUIRE_EQUAL( saturatingAddition( -2, -1 ), -3 );
    REQUIRE_EQUAL( saturatingAddition( -1, -2 ), -3 );

    constexpr auto MAX = std::numeric_limits<int64_t>::max();
    REQUIRE_EQUAL( saturatingAddition( MAX, int64_t( 0 ) ), MAX );
    REQUIRE_EQUAL( saturatingAddition( int64_t( 0 ), MAX ), MAX );

    REQUIRE_EQUAL( saturatingAddition( MAX, int64_t( 1 ) ), MAX );
    REQUIRE_EQUAL( saturatingAddition( int64_t( 1 ), MAX ), MAX );

    REQUIRE_EQUAL( saturatingAddition( MAX - 1, int64_t( 1 ) ), MAX );
    REQUIRE_EQUAL( saturatingAddition( int64_t( 1 ), MAX - 1 ), MAX );

    REQUIRE_EQUAL( saturatingAddition( MAX - 1, int64_t( 2 ) ), MAX );
    REQUIRE_EQUAL( saturatingAddition( int64_t( 2 ), MAX - 1 ), MAX );

    REQUIRE_EQUAL( saturatingAddition( MAX - 3, int64_t( 2 ) ), MAX - 1 );
    REQUIRE_EQUAL( saturatingAddition( int64_t( 2 ), MAX - 3 ), MAX - 1 );

    REQUIRE_EQUAL( saturatingAddition( MAX, MAX ), MAX );
    REQUIRE_EQUAL( saturatingAddition( MAX - 1, MAX - 1 ), MAX );

    REQUIRE_EQUAL( saturatingAddition( MAX, MAX - 1 ), MAX );
    REQUIRE_EQUAL( saturatingAddition( MAX - 1, MAX - 1 ), MAX );
}


void
testCountNewlines()
{
    static_assert( countNewlines( "a\nb\n" ) == 2 );
    REQUIRE_EQUAL( countNewlines( "" ), 0U );
    REQUIRE_EQUAL( countNewlines( " " ), 0U );
    REQUIRE_EQUAL( countNewlines( "\n" ), 1U );
    REQUIRE_EQUAL( countNewlines( "\n " ), 1U );
    REQUIRE_EQUAL( countNewlines( " \n" ), 1U );
    REQUIRE_EQUAL( countNewlines( "\n\n" ), 2U );
    REQUIRE_EQUAL( countNewlines( "\n \n" ), 2U );
    REQUIRE_EQUAL( countNewlines( " \n \n" ), 2U );
    REQUIRE_EQUAL( countNewlines( " \n \n " ), 2U );

    for ( const auto size : { 31U, 32U, 33U, 63U, 64U, 65U, 127U, 128U, 129U, 1000U } ) {
        std::string text( size, 'x' );
        size_t expected = 0;
        for ( size_t i = 0; i < text.size(); i += 7 ) {
            text[i] = '\n';
            ++expected;
        }
        if ( !text.empty() && ( text.back() != '\n' ) ) {
            text.back() = '\n';
            ++expected;
        }
        REQUIRE_EQUAL( countNewlines( text ), expected );
    }
}


void
testFindNthNewline()
{
    const auto NPOS = std::string_view::npos;

    const auto makeResult =
        [] ( std::size_t position, uint64_t lineCount ) {
            return FindNthNewlineResult{ .position = position, .remainingLineCount = lineCount };
        };

    REQUIRE_EQUAL( findNthNewline( "", 0 ), makeResult( NPOS, 0 ) );
    REQUIRE_EQUAL( findNthNewline( " ", 0 ), makeResult( NPOS, 0 ) );
    REQUIRE_EQUAL( findNthNewline( "\n ", 0 ), makeResult( NPOS, 0 ) );
    REQUIRE_EQUAL( findNthNewline( " \n", 0 ), makeResult( NPOS, 0 ) );

    REQUIRE_EQUAL( findNthNewline( "", 1 ), makeResult( NPOS, 1 ) );
    REQUIRE_EQUAL( findNthNewline( " ", 1 ), makeResult( NPOS, 1 ) );
    REQUIRE_EQUAL( findNthNewline( "\n ", 1 ), makeResult( 0, 0 ) );
    REQUIRE_EQUAL( findNthNewline( " \n", 1 ), makeResult( 1, 0 ) );
    REQUIRE_EQUAL( findNthNewline( " \n\n", 1 ), makeResult( 1, 0 ) );

    REQUIRE_EQUAL( findNthNewline( "", 2 ), makeResult( NPOS, 2 ) );
    REQUIRE_EQUAL( findNthNewline( " ", 2 ), makeResult( NPOS, 2 ) );
    REQUIRE_EQUAL( findNthNewline( "\n ", 2 ), makeResult( NPOS, 1 ) );
    REQUIRE_EQUAL( findNthNewline( " \n", 2 ), makeResult( NPOS, 1 ) );
    REQUIRE_EQUAL( findNthNewline( " \n\n", 2 ), makeResult( 2, 0 ) );
}


void
testStatisticsFormatting()
{
    /* A single sample has an undefined sample variance, and identical samples have zero spread. Both must
     * produce a finite, parseable value instead of casting NaN or infinity to int for the precision. */
    const auto oneSample = Statistics<double>( std::vector<double>{ 2.0 } ).formatAverageWithUncertainty();
    REQUIRE( oneSample.find( "nan" ) == std::string::npos );
    REQUIRE( std::isfinite( std::stod( oneSample ) ) );

    const auto identicalSamples =
        Statistics<double>( std::vector<double>{ 2.0, 2.0 } ).formatAverageWithUncertainty();
    REQUIRE( identicalSamples.find( "nan" ) == std::string::npos );
    REQUIRE_EQUAL( std::stod( identicalSamples ), 2.0 );

    const auto withBounds = Statistics<double>( std::vector<double>{ 2.0, 2.0 } )
                            .formatAverageWithUncertainty( true );
    REQUIRE( withBounds.find( "nan" ) == std::string::npos );
}


void
testCaseInsensitiveStringComparison()
{
    /* A high-bit byte is negative when char is signed, so passing it directly to std::tolower is undefined. */
    const std::string withHighBit = "abc\xFF";
    REQUIRE( endsWith( withHighBit, std::string( "c\xFF" ), /* caseSensitive */ false ) );

    REQUIRE( endsWith( std::string( "HeLLo" ), std::string( "LLO" ), false ) );
    REQUIRE( !endsWith( std::string( "HeLLo" ), std::string( "LOp" ), false ) );

    const std::string_view view = "Hello";
    REQUIRE( endsWith( view, "lo" ) );
    REQUIRE( !endsWith( view, "LO" ) );
}


void
testLoadUnaligned()
{
    const std::array<uint8_t, 4> bytes{ 0x12, 0x34, 0x56, 0x78 };
    const auto littleEndian = loadUnaligned<uint32_t, std::endian::little>( bytes.data() );
    const auto bigEndian = loadUnaligned<uint32_t, std::endian::big>( bytes.data() );
    REQUIRE_EQUAL( loadUnaligned<uint32_t>( bytes.data() ), littleEndian );
    REQUIRE_EQUAL( littleEndian, 0x78563412U );
    REQUIRE_EQUAL( bigEndian, 0x12345678U );

    const std::array<uint8_t, 8> bytes64{ 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF };
    const auto nativeEndian = loadUnaligned<uint64_t, std::endian::native>( bytes64.data() );
    const auto expectedNative = std::endian::native == std::endian::little
                                ? 0xEFCDAB8967452301ULL
                                : 0x0123456789ABCDEFULL;
    REQUIRE_EQUAL( nativeEndian, expectedNative );

    std::array<uint8_t, 4> storedLittle{};
    storeUnaligned( storedLittle.data(), littleEndian );
    REQUIRE( storedLittle == bytes );
    std::array<uint8_t, 4> storedBig{};
    storeUnaligned<uint32_t, std::endian::big>( storedBig.data(), bigEndian );
    REQUIRE( storedBig == bytes );
}


int
main()
{
    testUnsignedSaturatingAddition();
    testUnsignedSaturatingMultiplication();
    testUnsignedSaturatingSubtraction();
    testUnsignedCheckedArithmetic();
    testSignedSaturatingAddition();
    testCountNewlines();
    testFindNthNewline();
    testStatisticsFormatting();
    testCaseInsensitiveStringComparison();
    testLoadUnaligned();

    std::cout << "Tests successful: " << ( gnTests - gnTestErrors ) << " / " << gnTests << "\n";

    return gnTestErrors == 0 ? 0 : 1;
}
