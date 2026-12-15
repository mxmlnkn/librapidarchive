#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include <core/TestHelpers.hpp>
#include <filereader/BufferView.hpp>
#include <rapidgzip/gzip/AnalyzeFeatures.hpp>
#include <rapidgzip/gzip/GzipAnalyzer.hpp>
#include <rapidgzip/gzip/adler32.hpp>
#include <rapidgzip/gzip/zlib.hpp>


using namespace rapidgzip;
using namespace rapidgzip::deflate;


[[nodiscard]] std::vector<uint8_t>
makeStoredGzip( const std::vector<char>& payload )
{
    std::vector<uint8_t> result{ 0x1F, 0x8B, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03 };
    result.push_back( 0x01 );  /* BFINAL = 1, BTYPE = stored block. */
    const auto size = static_cast<uint16_t>( payload.size() );
    const auto invertedSize = static_cast<uint16_t>( ~size );
    result.push_back( static_cast<uint8_t>( size & 0xFF ) );
    result.push_back( static_cast<uint8_t>( size >> 8 ) );
    result.push_back( static_cast<uint8_t>( invertedSize & 0xFF ) );
    result.push_back( static_cast<uint8_t>( invertedSize >> 8 ) );
    result.insert( result.end(), payload.begin(), payload.end() );

    const auto checksum = rapidgzip::crc32( payload.data(), payload.size() );
    for ( size_t i = 0; i < 4; ++i ) {
        result.push_back( static_cast<uint8_t>( checksum >> ( 8 * i ) ) );
    }
    for ( size_t i = 0; i < 4; ++i ) {
        result.push_back( static_cast<uint8_t>( size >> ( 8 * i ) ) );
    }
    return result;
}


[[nodiscard]] std::vector<uint8_t>
makeStoredZlib( const std::vector<char>& payload )
{
    std::vector<uint8_t> result{ 0x78, 0x01 };
    result.push_back( 0x01 );  /* BFINAL = 1, BTYPE = stored block. */
    const auto size = static_cast<uint16_t>( payload.size() );
    const auto invertedSize = static_cast<uint16_t>( ~size );
    result.push_back( static_cast<uint8_t>( size & 0xFF ) );
    result.push_back( static_cast<uint8_t>( size >> 8 ) );
    result.push_back( static_cast<uint8_t>( invertedSize & 0xFF ) );
    result.push_back( static_cast<uint8_t>( invertedSize >> 8 ) );
    result.insert( result.end(), payload.begin(), payload.end() );

    Adler32Calculator adler32;
    adler32.reset();
    adler32.update( payload.data(), payload.size() );
    const auto checksum = adler32.adler32();
    for ( size_t i = 0; i < 4; ++i ) {
        result.push_back( static_cast<uint8_t>( checksum >> ( 8 * ( 3 - i ) ) ) );
    }
    return result;
}


[[nodiscard]] Error
analyzeBytes( const std::vector<uint8_t>& bytes )
{
    return analyze( std::make_unique<BufferViewFileReader>( bytes.data(), bytes.size() ) );
}


void
testEmptySpecificationSelectsEverything()
{
    const auto features = parseAnalyzeFeatures( "" );
    REQUIRE( features == AnalyzeFeatureSet::all() );
    REQUIRE( features.contains( AnalyzeFeature::BLOCK_INFO ) );
    REQUIRE( features.contains( AnalyzeFeature::HUFFMAN_INFO ) );
    REQUIRE( features.contains( AnalyzeFeature::BLOCK_STATS ) );
    REQUIRE( features.contains( AnalyzeFeature::HUFFMAN_STATS ) );
    REQUIRE( features.contains( AnalyzeFeature::STREAM_INFO ) );
    REQUIRE( features.contains( AnalyzeFeature::PROFILE ) );
}


void
testBareListSelectsExactly()
{
    const auto features = parseAnalyzeFeatures( "block-stats,huffman-stats" );
    REQUIRE( features == ( [] {
                               AnalyzeFeatureSet result;
                               result.set( AnalyzeFeature::BLOCK_STATS );
                               result.set( AnalyzeFeature::HUFFMAN_STATS );
                               return result;
                           }() ) );
    REQUIRE( !features.contains( AnalyzeFeature::BLOCK_INFO ) );
    REQUIRE( !features.contains( AnalyzeFeature::HUFFMAN_INFO ) );
    REQUIRE( !features.contains( AnalyzeFeature::STREAM_INFO ) );
    REQUIRE( !features.contains( AnalyzeFeature::PROFILE ) );
}


void
testPrefixesModifyDefault()
{
    {
        const auto features = parseAnalyzeFeatures( "-block-info" );
        REQUIRE( features == ( [] {
                                   auto result = AnalyzeFeatureSet::all();
                                   result.set( AnalyzeFeature::BLOCK_INFO, false );
                                   return result;
                               }() ) );
        REQUIRE( features.contains( AnalyzeFeature::HUFFMAN_INFO ) );
    }

    {
        const auto features = parseAnalyzeFeatures( "+huffman-stats,-block-info" );
        REQUIRE( features.contains( AnalyzeFeature::HUFFMAN_STATS ) );
        REQUIRE( !features.contains( AnalyzeFeature::BLOCK_INFO ) );
        REQUIRE( features.contains( AnalyzeFeature::BLOCK_STATS ) );
        REQUIRE( features.contains( AnalyzeFeature::STREAM_INFO ) );
    }

    {
        const auto features = parseAnalyzeFeatures( "+block-info" );
        REQUIRE( features == AnalyzeFeatureSet::all() );
    }
}


void
testWhitespaceAndAlias()
{
    const auto features = parseAnalyzeFeatures( " block-details , huffman-info " );
    REQUIRE( features.contains( AnalyzeFeature::BLOCK_INFO ) );
    REQUIRE( features.contains( AnalyzeFeature::HUFFMAN_INFO ) );
    REQUIRE( !features.contains( AnalyzeFeature::BLOCK_STATS ) );

    const auto prefixed = parseAnalyzeFeatures( " +huffman-info , -block-info " );
    REQUIRE( prefixed.contains( AnalyzeFeature::HUFFMAN_INFO ) );
    REQUIRE( !prefixed.contains( AnalyzeFeature::BLOCK_INFO ) );
    REQUIRE( prefixed.contains( AnalyzeFeature::BLOCK_STATS ) );
}


void
testInvalidSpecificationsThrow()
{
    REQUIRE_THROWS( parseAnalyzeFeatures( "unknown" ) );
    REQUIRE_THROWS( parseAnalyzeFeatures( "block-info,,block-stats" ) );
    REQUIRE_THROWS( parseAnalyzeFeatures( "+block-info,block-stats" ) );
    REQUIRE_THROWS( parseAnalyzeFeatures( "+" ) );
}


void
testAnalyzeBgzfExtra()
{
    /* BGZF stores the block size minus one as a little-endian uint16_t after the "BC" subfield header. */
    const std::string extra{ 'B', 'C', static_cast<char>( 0x02 ), static_cast<char>( 0x00 ),
                             static_cast<char>( 0x31 ), static_cast<char>( 0xC5 ) };
    StreamInterceptor coutInterceptor{ std::cout };
    analyzeExtraString( extra );
    const auto output = coutInterceptor.str();
    coutInterceptor.close();
    REQUIRE( output.find( "50482" ) != std::string::npos );
}


void
testAnalyzeDetectsCRC32Mismatch()
{
    const auto gzip = makeStoredGzip( { 'A', 'B' } );
    REQUIRE( analyzeBytes( gzip ) == Error::NONE );

    /* Mutate the stored payload but keep the footer ISIZE so that only the CRC32 can catch the corruption. */
    auto mutated = gzip;
    REQUIRE( mutated.size() > 15 );
    mutated[15] = 'C';
    REQUIRE( analyzeBytes( mutated ) == Error::LENGTH_CHECKSUM_MISMATCH );
}


void
testAnalyzeDetectsZlibChecksumMismatch()
{
    const auto zlib = makeStoredZlib( { 'A', 'B' } );
    REQUIRE( analyzeBytes( zlib ) == Error::NONE );

    /* Corrupt the payload while keeping the stored Adler32 so only checksum verification can catch it. */
    auto mutatedPayload = zlib;
    REQUIRE( mutatedPayload.size() > 12 );
    mutatedPayload[7] = 'C';
    REQUIRE( analyzeBytes( mutatedPayload ) == Error::LENGTH_CHECKSUM_MISMATCH );

    auto mutatedFooter = zlib;
    mutatedFooter.back() ^= 0x01U;
    REQUIRE( analyzeBytes( mutatedFooter ) == Error::LENGTH_CHECKSUM_MISMATCH );
}


void
testAnalyzeAcceptsTrailingZeroPadding()
{
    const auto gzip = makeStoredGzip( { 'A', 'B' } );
    const auto secondGzip = makeStoredGzip( { 'C', 'D' } );
    const auto zlib = makeStoredZlib( { 'A', 'B' } );
    const auto secondZlib = makeStoredZlib( { 'C', 'D' } );

    for ( size_t n = 1; n <= 8; ++n ) {
        auto paddedGzip = gzip;
        paddedGzip.insert( paddedGzip.end(), n, 0 );
        REQUIRE( analyzeBytes( paddedGzip ) == Error::NONE );

        auto paddedZlib = zlib;
        paddedZlib.insert( paddedZlib.end(), n, 0 );
        REQUIRE( analyzeBytes( paddedZlib ) == Error::NONE );
    }

    auto withNonZeroTrailingByteGzip = gzip;
    withNonZeroTrailingByteGzip.push_back( 0x01 );
    REQUIRE( analyzeBytes( withNonZeroTrailingByteGzip ) != Error::NONE );

    auto withNonZeroTrailingByteZlib = zlib;
    withNonZeroTrailingByteZlib.push_back( 0x01 );
    REQUIRE( analyzeBytes( withNonZeroTrailingByteZlib ) != Error::NONE );

    /* Leading zeros are rejected by the initial format detection before the member loop. */
    auto withLeadingZeros = gzip;
    withLeadingZeros.insert( withLeadingZeros.begin(), 2, 0 );
    bool leadingZerosThrew{ false };
    try {
        (void)analyzeBytes( withLeadingZeros );
    } catch ( const std::invalid_argument& ) {
        leadingZerosThrew = true;
    }
    REQUIRE( leadingZerosThrew );

    /* Concatenated members without padding are valid. */
    auto concatenatedGzip = gzip;
    concatenatedGzip.insert( concatenatedGzip.end(), secondGzip.begin(), secondGzip.end() );
    REQUIRE( analyzeBytes( concatenatedGzip ) == Error::NONE );

    auto concatenatedZlib = zlib;
    concatenatedZlib.insert( concatenatedZlib.end(), secondZlib.begin(), secondZlib.end() );
    REQUIRE( analyzeBytes( concatenatedZlib ) == Error::NONE );

    /* Zeros before another member are trailing garbage, not padding. */
    auto withZeroGapGzip = gzip;
    withZeroGapGzip.insert( withZeroGapGzip.end(), 2, 0 );
    withZeroGapGzip.insert( withZeroGapGzip.end(), secondGzip.begin(), secondGzip.end() );
    REQUIRE( analyzeBytes( withZeroGapGzip ) != Error::NONE );

    auto withZeroGapZlib = zlib;
    withZeroGapZlib.insert( withZeroGapZlib.end(), 2, 0 );
    withZeroGapZlib.insert( withZeroGapZlib.end(), secondZlib.begin(), secondZlib.end() );
    REQUIRE( analyzeBytes( withZeroGapZlib ) != Error::NONE );
}


[[nodiscard]] std::vector<uint8_t>
makeTwoBlockFlushedGzip( const std::vector<uint8_t>& blockData )
{
    z_stream stream{};
    stream.zalloc = Z_NULL;
    stream.zfree = Z_NULL;
    stream.opaque = Z_NULL;
    REQUIRE_EQUAL( deflateInit2( &stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, /* gzip */ 15 + 16, 8,
                                 Z_DEFAULT_STRATEGY ),
                   Z_OK );

    std::vector<uint8_t> result( 4 * blockData.size() + 1024 );
    stream.next_in = const_cast<Bytef*>( blockData.data() );
    stream.avail_in = static_cast<uInt>( blockData.size() );
    stream.next_out = result.data();
    stream.avail_out = static_cast<uInt>( result.size() );
    REQUIRE_EQUAL( ::deflate( &stream, Z_SYNC_FLUSH ), Z_OK );

    stream.next_in = const_cast<Bytef*>( blockData.data() );
    stream.avail_in = static_cast<uInt>( blockData.size() );
    REQUIRE_EQUAL( ::deflate( &stream, Z_FINISH ), Z_STREAM_END );
    result.resize( stream.total_out );
    REQUIRE_EQUAL( deflateEnd( &stream ), Z_OK );
    return result;
}


[[nodiscard]] uint64_t
parseBackreferenceCount( const std::string& output )
{
    const std::string prefix = "    Number of back-references        : ";
    uint64_t total = 0;
    size_t position = output.find( prefix );
    REQUIRE( position != std::string::npos );
    while ( position != std::string::npos ) {
        const auto lineEnd = output.find( '\n', position );
        total += std::stoull( output.substr( position + prefix.size(), lineEnd - position - prefix.size() ) );
        position = output.find( prefix, lineEnd );
    }
    return total;
}


[[nodiscard]] std::vector<uint8_t>
makeTwoBlockGzip()
{
    std::vector<uint8_t> blockData( 100 );
    for ( size_t i = 0; i < blockData.size(); ++i ) {
        blockData[i] = static_cast<uint8_t>( i );
    }
    return makeTwoBlockFlushedGzip( blockData );
}


void
testAnalyzeAcceptsMultiBlockGzip()
{
    const auto gzip = makeTwoBlockGzip();
    REQUIRE( analyzeBytes( gzip ) == Error::NONE );
}


void
testAnalyzeUnknownSizeEOF()
{
    const auto gzip = makeStoredGzip( { 'A', 'B' } );
    const auto plainZlib = makeStoredZlib( { 'A', 'B' } );
    std::vector<uint8_t> paddedGzip = gzip;
    paddedGzip.insert( paddedGzip.end(), 4, 0 );
    std::vector<uint8_t> paddedZlib = plainZlib;
    paddedZlib.insert( paddedZlib.end(), 4, 0 );

    const AnalyzeFeatureSet noFeatures;
    for ( const auto& data : { gzip, paddedGzip, plainZlib, paddedZlib } ) {
        REQUIRE( analyze( std::make_unique<UnknownSizeFileReader>( data ), false, noFeatures ) == Error::NONE );
    }

    auto concatenatedGzip = gzip;
    concatenatedGzip.insert( concatenatedGzip.end(), gzip.begin(), gzip.end() );
    REQUIRE( analyze( std::make_unique<UnknownSizeFileReader>( concatenatedGzip ), false, noFeatures ) == Error::NONE );

    auto withNonZeroTail = gzip;
    withNonZeroTail.push_back( 0x01 );
    REQUIRE( analyze( std::make_unique<UnknownSizeFileReader>( withNonZeroTail ), false, noFeatures )
             != Error::NONE );
}


void
testAnalyzeRejectsTruncatedStreams()
{
    const AnalyzeFeatureSet noFeatures;

    const auto truncatedHeaderOnly =
        [] ( const std::vector<uint8_t>& data, const size_t size ) {
            return std::vector<uint8_t>( data.begin(), data.begin() + static_cast<std::ptrdiff_t>( size ) );
        };

    const auto gzip = makeStoredGzip( { 'A', 'B' } );
    const auto headerOnly = truncatedHeaderOnly( gzip, 10 );
    REQUIRE( analyzeBytes( headerOnly ) == Error::END_OF_FILE );
    REQUIRE( analyze( std::make_unique<UnknownSizeFileReader>( headerOnly ), false, noFeatures )
             == Error::END_OF_FILE );

    /* A non-final stored block ending at EOF has no footer and no following block. */
    auto truncatedAfterBlock = gzip;
    truncatedAfterBlock[10] &= static_cast<uint8_t>( ~0x01U );
    truncatedAfterBlock.resize( 10 + 1 + 4 + 2 );
    REQUIRE( analyzeBytes( truncatedAfterBlock ) == Error::END_OF_FILE );
    REQUIRE( analyze( std::make_unique<UnknownSizeFileReader>( truncatedAfterBlock ), false, noFeatures )
             == Error::END_OF_FILE );

    const auto zlib = makeStoredZlib( { 'A', 'B' } );
    const auto zlibHeaderOnly = truncatedHeaderOnly( zlib, 2 );
    REQUIRE( analyzeBytes( zlibHeaderOnly ) == Error::END_OF_FILE );
    REQUIRE( analyze( std::make_unique<UnknownSizeFileReader>( zlibHeaderOnly ), false, noFeatures )
             == Error::END_OF_FILE );

    /* Raw DEFLATE without its final block is truncated, while a complete final stored block remains valid. */
    const std::vector<uint8_t> rawTruncated{ 0x00, 0x02, 0x00, 0xFD, 0xFF, 'A', 'B' };
    const std::vector<uint8_t> rawComplete{ 0x01, 0x02, 0x00, 0xFD, 0xFF, 'A', 'B' };
    REQUIRE( analyzeBytes( rawTruncated ) == Error::END_OF_FILE );
    REQUIRE( analyze( std::make_unique<UnknownSizeFileReader>( rawTruncated ), false, noFeatures )
             == Error::END_OF_FILE );
    REQUIRE( analyzeBytes( rawComplete ) == Error::NONE );
    REQUIRE( analyze( std::make_unique<UnknownSizeFileReader>( rawComplete ), false, noFeatures ) == Error::NONE );
}


void
testAnalyzeKeepsBackreferenceTrackingAfterReset()
{
    const auto gzip = makeTwoBlockGzip();

    AnalyzeFeatureSet features;
    features.set( AnalyzeFeature::BLOCK_INFO );
    StreamInterceptor coutInterceptor{ std::cout };
    const auto result = analyze( std::make_unique<BufferViewFileReader>( gzip.data(), gzip.size() ),
                                 /* verbose */ false, features );
    const auto output = coutInterceptor.str();
    coutInterceptor.close();
    REQUIRE( result == Error::NONE );
    REQUIRE( parseBackreferenceCount( output ) > 0 );
}


int
main()
{
    testEmptySpecificationSelectsEverything();
    testBareListSelectsExactly();
    testPrefixesModifyDefault();
    testWhitespaceAndAlias();
    testInvalidSpecificationsThrow();
    testAnalyzeBgzfExtra();
    testAnalyzeDetectsCRC32Mismatch();
    testAnalyzeDetectsZlibChecksumMismatch();
    testAnalyzeAcceptsTrailingZeroPadding();
    testAnalyzeAcceptsMultiBlockGzip();
    testAnalyzeKeepsBackreferenceTrackingAfterReset();
    testAnalyzeUnknownSizeEOF();
    testAnalyzeRejectsTruncatedStreams();

    std::cout << "Tests successful: " << ( gnTests - gnTestErrors ) << " / " << gnTests << "\n";

    return gnTestErrors == 0 ? 0 : 1;
}
