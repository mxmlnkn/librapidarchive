#include <iostream>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <core/common.hpp>
#include <core/VectorView.hpp>
#include <core/FileUtils.hpp>
#include <core/TestHelpers.hpp>
#include <filereader/BufferView.hpp>
#include <filereader/Shared.hpp>
#include <filereader/Standard.hpp>
#include <rapidgzip/gzip/crc32.hpp>
#include <rapidgzip/gzip/deflate.hpp>
#include <rapidgzip/gzip/GzipReader.hpp>
#include <rapidgzip/gzip/zlib.hpp>
#ifdef LIBRAPIDARCHIVE_WITH_ISAL
    #include <rapidgzip/gzip/isal.hpp>
#endif


using namespace std::literals;

using namespace rapidgzip;


[[nodiscard]] std::vector<std::byte>
createRandomData( uint64_t                      size,
                  const std::vector<std::byte>& allowedSymbols )
{
    std::mt19937_64 randomEngine;
    std::vector<std::byte> result( size );
    for ( auto& x : result ) {
        x = allowedSymbols[static_cast<size_t>( randomEngine() ) % allowedSymbols.size()];
    }
    return result;
}


template<typename InflateWrapper>
void
testGettingFooter()
{
    /* As there are 4 symbols, 2 bits per symbol should suffice and as the data is random, almost no backreferences
     * should be viable. This leads to a compression ratio of ~4, which is large enough for splitting and benign
     * enough to have multiple chunks with fairly little uncompressed data. */
    constexpr auto DNA_SYMBOLS = "ACGT"sv;
    std::vector<std::byte> allowedSymbols( DNA_SYMBOLS.size() );
    std::transform( DNA_SYMBOLS.begin(), DNA_SYMBOLS.end(), allowedSymbols.begin(),
                    [] ( const auto c ) { return static_cast<std::byte>( c ); } );

    const auto randomDNA = createRandomData( 16_Ki, allowedSymbols );
    const auto compressedRandomDNA = compressWithZlib( randomDNA, CompressionStrategy::HUFFMAN_ONLY );

    auto fileReader = std::make_unique<SharedFileReader>(
        std::make_unique<BufferViewFileReader>( compressedRandomDNA ) );
    gzip::BitReader bitReader( std::move( fileReader ) );
    bitReader.seek( 10 * CHAR_BIT );  // Deflate wrapper expects to start at deflate block
    InflateWrapper inflateWrapper( std::move( bitReader ) );

    std::vector<std::byte> decompressedResult( randomDNA.size() );
    auto [decompressedSize, footer] = inflateWrapper.readStream(
        reinterpret_cast<uint8_t*>( decompressedResult.data() ), decompressedResult.size() );
    REQUIRE_EQUAL( decompressedSize, randomDNA.size() );

    uint8_t dummy{ 0 };

    REQUIRE( footer.has_value() );
    REQUIRE_EQUAL( inflateWrapper.tellCompressed(), compressedRandomDNA.size() * BYTE_SIZE );
    std::tie( decompressedSize, footer ) = inflateWrapper.readStream( &dummy, 1 );
    REQUIRE( !footer.has_value() );

    REQUIRE_EQUAL( decompressedSize, 0U );
    REQUIRE_EQUAL( inflateWrapper.tellCompressed(), compressedRandomDNA.size() * BYTE_SIZE );
    if ( footer ) {
        REQUIRE_EQUAL( footer->gzipFooter.uncompressedSize, randomDNA.size() );
    }
}


void
testGzipHeaderSkip()
{
    const std::vector<std::byte> dataToCompress = { std::byte( 'A' ) };
    const auto compressedData = compressWithZlib( dataToCompress );
    std::vector<std::byte> decompressedResult( dataToCompress.size() );

    /* 2^15 = 32 KiB window buffer and minus signaling raw deflate stream to decode.
     * > The current implementation of inflateInit2() does not process any header information --
     * > that is deferred until inflate() is called.
     * Because of this, we don't have to ensure that enough data is available and/or calling it a
     * second time to read the rest of the header. */
    const auto windowFlags = /* decode gzip */ 16 + /* 2^15 buffer */ 15;

    z_stream stream{};
    {
        stream.zalloc = Z_NULL;     /* used to allocate the internal state */
        stream.zfree = Z_NULL;      /* used to free the internal state */
        stream.opaque = Z_NULL;     /* private data object passed to zalloc and zfree */

        stream.avail_in = 0;        /* number of bytes available at next_in */
        stream.next_in = Z_NULL;    /* next input byte */

        stream.avail_out = 0;       /* remaining free space at next_out */
        stream.next_out = Z_NULL;   /* next output byte will go here */
        stream.total_out = 0;       /* total amount of bytes read */

        stream.msg = nullptr;
    }

    stream.next_out = reinterpret_cast<Bytef*>( decompressedResult.data() );
    stream.avail_out = decompressedResult.size();

    /* Check that skipping over gzip header to first block works */
    {
        auto stream2 = stream;
        stream2.next_in = const_cast<Bytef*>( reinterpret_cast<const Bytef*>( compressedData.data() ) );
        stream2.avail_in = compressedData.size();

        if ( inflateInit2( &stream2, windowFlags ) != Z_OK ) {
            throw std::runtime_error( "Probably encountered invalid gzip header!" );
        }

        REQUIRE_EQUAL( stream2.avail_in, compressedData.size() );

        const auto errorCode = inflate( &stream2, Z_BLOCK );
        REQUIRE_EQUAL( errorCode, Z_OK );
        REQUIRE_EQUAL( stream2.avail_in, compressedData.size() - 10 );

        inflateEnd( &stream2 );
    }

    /* Check that skipping over gzip header to first block works with insufficient input data. */
    {
        auto stream2 = stream;
        stream2.next_in = const_cast<Bytef*>( reinterpret_cast<const Bytef*>( compressedData.data() ) );
        stream2.avail_in = 5;

        if ( inflateInit2( &stream2, windowFlags ) != Z_OK ) {
            throw std::runtime_error( "Probably encountered invalid gzip header!" );
        }

        REQUIRE_EQUAL( stream2.avail_in, 5U );

        const auto errorCode = inflate( &stream2, Z_BLOCK );
        /* This shows that insufficient input cannot be discerned from gzip header read like this. */
        REQUIRE_EQUAL( errorCode, Z_OK );

        /* In order to do the CRC32 computation ourselves, we have to skip over the gzip header
         * and call inflateInit2 with negative window flags again.
         * There is no way to assuredly read only over the gzip header and nothing more with "inflate" because:
         *  - inflate with z_BLOCk argument stops after reading the gzip header but it can also
         *    stop because there is insufficient input data and the result code is exactly the same.
         *    If avail_in > 0 after this read, then we can be sure that it skipped the gzip header
         *    but if avail_in = 0, then we cannot discern the case of insufficient input data from
         *    the case that the input data accidentally exactly equaled the gzip header size!
         *  - To remedy the above, one could try to ensure that we always call inflate with sufficient
         *    avail_in for any gzip header size but the gzip header can be arbitrarily large because
         *    strings like the file name are only zero-terminated as opposed to being specified by
         *    e.g. an 8-bit string length.
         * The solutions is to use inflateGetHeader in between inflateInit2 and inflate and
         */
        inflateEnd( &stream2 );
    }

    /* Same as above but use inflateGetHeader. */
    {
        auto stream2 = stream;
        stream2.next_in = const_cast<Bytef*>( reinterpret_cast<const Bytef*>( compressedData.data() ) );
        stream2.avail_in = 5;

        if ( inflateInit2( &stream2, windowFlags ) != Z_OK ) {
            throw std::runtime_error( "Probably encountered invalid gzip header!" );
        }
        gz_header gzipHeader{};
        /* -1 if it is a zlib stream, which has no gzip header
         * 1 if done and header CRC has been verified */
        gzipHeader.done = 2;
        const auto getHeaderSetupError = inflateGetHeader( &stream2, &gzipHeader );
        REQUIRE_EQUAL( getHeaderSetupError, Z_OK );
        REQUIRE_EQUAL( gzipHeader.done, 0 );

        REQUIRE_EQUAL( stream2.avail_in, 5U );

        const auto errorCode1 = inflate( &stream2, Z_BLOCK );
        REQUIRE_EQUAL( errorCode1, Z_OK );
        REQUIRE_EQUAL( stream2.avail_in, 0U );
        REQUIRE_EQUAL( gzipHeader.done, 0 );

        /* This tests reading the gzip header when the input contains exactly as much data as needed. */
        stream2.next_in = const_cast<Bytef*>( reinterpret_cast<const Bytef*>( compressedData.data() + 5 ) );
        stream2.avail_in = 5;
        const auto errorCode2 = inflate( &stream2, Z_BLOCK );
        REQUIRE_EQUAL( errorCode2, Z_OK );
        REQUIRE_EQUAL( stream2.avail_in, 0U );
        REQUIRE_EQUAL( gzipHeader.done, 1 );

        inflateEnd( &stream2 );
    }
}


template<typename InflateWrapper>
void
testMultiGzipStream()
{
    const std::vector<std::byte> dataToCompress = { std::byte( 'A' ) };
    auto compressedData = compressWithZlib( dataToCompress );

    /* Duplicate gzip stream. */
    const auto singleGzipStreamSize = compressedData.size();
    compressedData.resize( 2 * singleGzipStreamSize );
    std::copy( compressedData.begin(), compressedData.begin() + singleGzipStreamSize,
               compressedData.begin() + singleGzipStreamSize );
    const std::vector<std::byte> expectedResult = { std::byte( 'A' ), std::byte( 'A' ) };

    auto fileReader = std::make_unique<SharedFileReader>(
        std::make_unique<BufferViewFileReader>( compressedData ) );
    gzip::BitReader bitReader( std::move( fileReader ) );
    bitReader.seek( 10 * CHAR_BIT );  // Deflate wrapper expects to start at deflate block
    InflateWrapper inflateWrapper( std::move( bitReader ) );

    std::vector<std::byte> decompressedResult( expectedResult.size(), std::byte( 1 ) );

    /* Each read call only reads up to the first deflate stream end. */
    auto [decompressedSize, footer] = inflateWrapper.readStream(
        reinterpret_cast<uint8_t*>( decompressedResult.data() ), decompressedResult.size() );
    REQUIRE_EQUAL( decompressedSize, dataToCompress.size() );
    /* InflateWrapper reads the next gzip header right after encountering any footer! */
    constexpr auto GZIP_HEADER_SIZE = 10U;
    REQUIRE_EQUAL( inflateWrapper.tellCompressed(), ( compressedData.size() / 2 + GZIP_HEADER_SIZE ) * BYTE_SIZE );

    std::tie( decompressedSize, footer ) = inflateWrapper.readStream(
        reinterpret_cast<uint8_t*>( decompressedResult.data() + 1U ), dataToCompress.size() );
    REQUIRE_EQUAL( decompressedSize, dataToCompress.size() );

    REQUIRE( footer.has_value() );
    REQUIRE_EQUAL( inflateWrapper.tellCompressed(), compressedData.size() * BYTE_SIZE );
    REQUIRE( decompressedResult == expectedResult );
}


[[nodiscard]] std::vector<uint8_t>
createEmptyStoredGzipStream( const size_t additionalEmptyBlocks = 0 )
{
    /* An empty gzip stream whose deflate stream consists of empty stored blocks as written, e.g., by libdeflate
     * for empty input. The final block ends byte-aligned, which must not be mistaken for the end of data. */
    std::vector<uint8_t> result = {
        0x1F, 0x8B, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF,  // gzip header
    };
    for ( size_t i = 0; i < additionalEmptyBlocks; ++i ) {
        result.insert( result.end(), { 0x00, 0x00, 0x00, 0xFF, 0xFF } );  // non-final stored block, LEN = 0
    }
    result.insert( result.end(), { 0x01, 0x00, 0x00, 0xFF, 0xFF } );  // final stored block, LEN = 0
    result.insert( result.end(), { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } );  // CRC32, ISIZE
    return result;
}


template<typename InflateWrapper>
void
testConcatenatedGzipStreams( const std::vector<std::vector<uint8_t>>& gzipStreams,
                             const std::vector<std::byte>&            expectedResult )
{
    std::vector<uint8_t> compressedData;
    for ( const auto& gzipStream : gzipStreams ) {
        compressedData.insert( compressedData.end(), gzipStream.begin(), gzipStream.end() );
    }

    auto fileReader = std::make_unique<SharedFileReader>(
        std::make_unique<BufferViewFileReader>( compressedData ) );
    gzip::BitReader bitReader( std::move( fileReader ) );
    bitReader.seek( 10 * CHAR_BIT );  // Deflate wrapper expects to start at deflate block
    InflateWrapper inflateWrapper( std::move( bitReader ), compressedData.size() * BYTE_SIZE );

    std::vector<std::byte> decompressedResult;
    std::array<std::byte, 1_Ki> buffer{};
    size_t footerCount{ 0 };
    /* Bound the number of calls so that a no-progress bug makes the test fail instead of hang. */
    constexpr auto MAX_READ_CALLS = 100U;
    for ( size_t i = 0; ( i < MAX_READ_CALLS ) && ( footerCount < gzipStreams.size() ); ++i ) {
        const auto oldOffset = inflateWrapper.tellCompressed();
        const auto [decompressedSize, footer] = inflateWrapper.readStream(
            reinterpret_cast<uint8_t*>( buffer.data() ), buffer.size() );
        decompressedResult.insert( decompressedResult.end(), buffer.begin(),
                                   buffer.begin() + static_cast<std::ptrdiff_t>( decompressedSize ) );
        if ( footer ) {
            ++footerCount;
            REQUIRE( oldOffset != inflateWrapper.tellCompressed() );
        }
    }
    REQUIRE_EQUAL( footerCount, gzipStreams.size() );
    REQUIRE( decompressedResult == expectedResult );
    REQUIRE_EQUAL( inflateWrapper.tellCompressed(), compressedData.size() * BYTE_SIZE );

    std::byte dummy{ 0 };
    const auto endOffset = inflateWrapper.tellCompressed();
    const auto [decompressedSize, footer] = inflateWrapper.readStream(
        reinterpret_cast<uint8_t*>( &dummy ), 1U );
    REQUIRE_EQUAL( decompressedSize, 0U );
    REQUIRE( !footer.has_value() );
    REQUIRE_EQUAL( inflateWrapper.tellCompressed(), endOffset );
}


template<typename InflateWrapper>
void
testEmptyGzipStreamPlacement()
{
    const std::vector<std::byte> dataToCompress = { std::byte( 'A' ) };
    const auto singleGzipStream = compressWithZlib( dataToCompress );
    const auto emptyGzipStream = createEmptyStoredGzipStream();
    const auto emptyGzipStreamWithTwoBlocks = createEmptyStoredGzipStream( 1 );
    const std::vector<std::byte> expectedResult = { std::byte( 'A' ) };

    testConcatenatedGzipStreams<InflateWrapper>( { emptyGzipStream, singleGzipStream }, expectedResult );
    testConcatenatedGzipStreams<InflateWrapper>( { singleGzipStream, emptyGzipStream }, expectedResult );
    testConcatenatedGzipStreams<InflateWrapper>( { emptyGzipStream, emptyGzipStream, singleGzipStream },
                                                 expectedResult );
    testConcatenatedGzipStreams<InflateWrapper>( { emptyGzipStreamWithTwoBlocks, singleGzipStream },
                                                 expectedResult );
    testConcatenatedGzipStreams<InflateWrapper>( { singleGzipStream, emptyGzipStreamWithTwoBlocks },
                                                 expectedResult );
}


[[nodiscard]] std::vector<uint8_t>
createEmptyStoredZlibStream()
{
    return {
        0x78, 0x9C,                                      // zlib header
        0x01, 0x00, 0x00, 0xFF, 0xFF,                    // final stored block, LEN = 0
        0x00, 0x00, 0x00, 0x01,                          // Adler32 of empty data
    };
}


template<typename InflateWrapper>
void
testEmptyStoredZlibStream()
{
    const auto compressedData = createEmptyStoredZlibStream();

    auto fileReader = std::make_unique<SharedFileReader>(
        std::make_unique<BufferViewFileReader>( compressedData ) );
    gzip::BitReader bitReader( std::move( fileReader ) );
    bitReader.seek( 2 * CHAR_BIT );  // Deflate wrapper expects to start at deflate block
    InflateWrapper inflateWrapper( std::move( bitReader ), compressedData.size() * BYTE_SIZE );
    inflateWrapper.setFileType( FileType::ZLIB );

    std::byte dummy{ 0 };
    auto [decompressedSize, footer] = inflateWrapper.readStream(
        reinterpret_cast<uint8_t*>( &dummy ), 1U );
    REQUIRE_EQUAL( decompressedSize, 0U );
    REQUIRE( footer.has_value() );
    /* The zlib Adler-32 of empty data is 1. Also pins the big-endian footer parsing. */
    if ( footer ) {
        REQUIRE_EQUAL( footer->zlibFooter.adler32, 1U );
    }
    REQUIRE_EQUAL( inflateWrapper.tellCompressed(), compressedData.size() * BYTE_SIZE );

    const auto endOffset = inflateWrapper.tellCompressed();
    std::tie( decompressedSize, footer ) = inflateWrapper.readStream(
        reinterpret_cast<uint8_t*>( &dummy ), 1U );
    REQUIRE_EQUAL( decompressedSize, 0U );
    REQUIRE( !footer.has_value() );
    REQUIRE_EQUAL( inflateWrapper.tellCompressed(), endOffset );
}


template<typename InflateWrapper>
void
testEmptyInputHeader()
{
    /* This is the gztool-index case: an empty compressed window makes refillBuffer a no-op, leaving
     * next_in == nullptr and avail_in == 0. Reading a header from such a stream used to call
     * memcpy(..., nullptr, 0), which UBSan reports. */
    const std::vector<uint8_t> empty;
    gzip::BitReader bitReader(
        std::make_unique<BufferViewFileReader>( empty ) );
    InflateWrapper inflateWrapper( std::move( bitReader ), /* encodedUntilOffset */ 0U );
    inflateWrapper.setFileType( FileType::ZLIB );
    inflateWrapper.setStartWithHeader( true );

    std::byte dummy{ 0 };
    bool threw{ false };
    size_t decompressedSize{ 0 };
    try {
        std::tie( decompressedSize, std::ignore ) =
            inflateWrapper.readStream( reinterpret_cast<uint8_t*>( &dummy ), 1U );
    } catch ( const std::exception& ) {
        threw = true;
    }
    /* The important part is executing readBytes on an empty input buffer. Whether the missing header
     * is reported as an exception or as zero decoded bytes depends on the wrapper. */
    REQUIRE( threw || ( decompressedSize == 0 ) );
}


template<typename InflateWrapper>
void
testEmptyInitialWindow( const std::filesystem::path& rootFolder )
{
    /* An empty window is valid at the start of a raw deflate stream. Passing a null/zero dictionary to
     * zlib/ISA-L was undefined behavior (UBSan) before the empty-window guard. */
    const auto compressed = readFile<std::vector<uint8_t> >( rootFolder / "base64-32KiB.deflate" );

    gzip::BitReader bitReader(
        std::make_unique<BufferViewFileReader>( compressed ) );
    InflateWrapper inflateWrapper( std::move( bitReader ), compressed.size() * BYTE_SIZE );
    inflateWrapper.setFileType( FileType::DEFLATE );
    inflateWrapper.setWindow( VectorView<uint8_t>{} );

    std::vector<uint8_t> output( 32_Ki );
    const auto [decompressedSize, footer] = inflateWrapper.readStream( output.data(), output.size() );
    REQUIRE_EQUAL( decompressedSize, output.size() );
    (void)footer;
}


template<typename InflateWrapper>
void
testInvalidZlibHeader()
{
    /* Not a valid zlib header. This is malformed input and must not be reported as an internal logic error. */
    const std::vector<uint8_t> compressedData{ 0x00, 0x00, 0x00, 0x00 };
    gzip::BitReader bitReader(
        std::make_unique<BufferViewFileReader>( compressedData ) );
    InflateWrapper inflateWrapper( std::move( bitReader ) );
    inflateWrapper.setFileType( FileType::ZLIB );
    inflateWrapper.setStartWithHeader( true );

    std::byte dummy{ 0 };
    bool threwDomainError{ false };
    try {
        (void)inflateWrapper.readStream( reinterpret_cast<uint8_t*>( &dummy ), 1U );
    } catch ( const std::domain_error& ) {
        threwDomainError = true;
    } catch ( const std::exception& ) {}
    REQUIRE( threwDomainError );
}


template<typename InflateWrapper>
void
testZlibFooter( const std::filesystem::path& rootFolder )
{
    const auto compressed = readFile<std::vector<uint8_t> >( rootFolder / "base64-32KiB.zlib" );

    auto fileReader = std::make_unique<SharedFileReader>(
        std::make_unique<BufferViewFileReader>( compressed ) );
    gzip::BitReader bitReader( std::move( fileReader ) );
    bitReader.seek( 2 * CHAR_BIT );  // The wrapper starts at the deflate block, after the zlib header.
    InflateWrapper inflateWrapper( std::move( bitReader ), compressed.size() * BYTE_SIZE );
    inflateWrapper.setFileType( FileType::ZLIB );

    std::vector<uint8_t> output( 32_Ki );
    const auto [decompressedSize, footer] = inflateWrapper.readStream( output.data(), output.size() );
    REQUIRE_EQUAL( decompressedSize, output.size() );
    REQUIRE( footer.has_value() );
    if ( footer ) {
        /* Adler-32 of the uncompressed base64-32KiB data. This pins the big-endian footer parsing. */
        REQUIRE_EQUAL( footer->zlibFooter.adler32, 0x523450faU );
    }
}

template<typename InflateWrapper>
void
testNoProgressAfterStreamEnd()
{
    const std::vector<std::byte> dataToCompress = { std::byte( 'A' ), std::byte( 'B' ) };

    struct TestCase
    {
        ContainerFormat containerFormat;
        FileType fileType;
        size_t headerSize;
    };

    for ( const auto& testCase : std::vector<TestCase>{
        { .containerFormat = ContainerFormat::GZIP, .fileType = FileType::GZIP, .headerSize = 10U },
        { .containerFormat = ContainerFormat::ZLIB, .fileType = FileType::ZLIB, .headerSize = 2U },
        { .containerFormat = ContainerFormat::DEFLATE, .fileType = FileType::DEFLATE, .headerSize = 0U },
    } )
    {
        const auto compressedData = compressWithZlib(
            dataToCompress, CompressionStrategy::DEFAULT, {}, testCase.containerFormat );

        auto fileReader = std::make_unique<SharedFileReader>(
            std::make_unique<BufferViewFileReader>( compressedData ) );
        gzip::BitReader bitReader( std::move( fileReader ) );
        bitReader.seek( testCase.headerSize * BYTE_SIZE );
        InflateWrapper inflateWrapper( std::move( bitReader ), compressedData.size() * BYTE_SIZE );
        inflateWrapper.setFileType( testCase.fileType );

        std::vector<std::byte> decompressedResult( dataToCompress.size() );
        auto [decompressedSize, footer] = inflateWrapper.readStream(
            reinterpret_cast<uint8_t*>( decompressedResult.data() ), decompressedResult.size() );
        REQUIRE_EQUAL( decompressedSize, dataToCompress.size() );
        REQUIRE( footer.has_value() );
        REQUIRE_EQUAL( inflateWrapper.tellCompressed(), compressedData.size() * BYTE_SIZE );

        /* Once the stream has ended, readStream must not read bogus footers. Otherwise, callers that loop
         * until no footer is returned anymore could loop forever. */
        for ( size_t i = 0; i < 10; ++i ) {
            std::byte dummy{ 0 };
            const auto oldOffset = inflateWrapper.tellCompressed();
            std::tie( decompressedSize, footer ) = inflateWrapper.readStream(
                reinterpret_cast<uint8_t*>( &dummy ), 1U );
            REQUIRE_EQUAL( decompressedSize, 0U );
            REQUIRE( !footer.has_value() );
            REQUIRE_EQUAL( inflateWrapper.tellCompressed(), oldOffset );
        }
    }
}


template<typename InflateWrapper>
void
testEmptyStoredGzipStream()
{
    const std::vector<std::byte> dataToCompress = { std::byte( 'A' ) };
    const auto singleGzipStream = compressWithZlib( dataToCompress );

    using Bytes = std::decay_t<decltype( singleGzipStream )>;
    const auto emptyStoredGzipStream = createEmptyStoredGzipStream();

    Bytes compressedData;
    compressedData.insert( compressedData.end(), singleGzipStream.begin(), singleGzipStream.end() );
    compressedData.insert( compressedData.end(), emptyStoredGzipStream.begin(), emptyStoredGzipStream.end() );
    compressedData.insert( compressedData.end(), singleGzipStream.begin(), singleGzipStream.end() );
    const std::vector<std::byte> expectedResult = { std::byte( 'A' ), std::byte( 'A' ) };

    auto fileReader = std::make_unique<SharedFileReader>(
        std::make_unique<BufferViewFileReader>( compressedData ) );
    gzip::BitReader bitReader( std::move( fileReader ) );
    bitReader.seek( 10 * CHAR_BIT );  // Deflate wrapper expects to start at deflate block
    InflateWrapper inflateWrapper( std::move( bitReader ), compressedData.size() * BYTE_SIZE );

    std::vector<std::byte> decompressedResult( expectedResult.size(), std::byte( 1 ) );
    constexpr auto GZIP_HEADER_SIZE = 10U;

    auto [decompressedSize, footer] = inflateWrapper.readStream(
        reinterpret_cast<uint8_t*>( decompressedResult.data() ), decompressedResult.size() );
    REQUIRE_EQUAL( decompressedSize, dataToCompress.size() );
    REQUIRE( footer.has_value() );

    /* The empty stream must return its footer instead of signaling the end of data. */
    std::tie( decompressedSize, footer ) = inflateWrapper.readStream(
        reinterpret_cast<uint8_t*>( decompressedResult.data() + 1U ), dataToCompress.size() );
    REQUIRE_EQUAL( decompressedSize, 0U );
    REQUIRE( footer.has_value() );
    REQUIRE_EQUAL( inflateWrapper.tellCompressed(),
                   ( singleGzipStream.size() + emptyStoredGzipStream.size() + GZIP_HEADER_SIZE ) * BYTE_SIZE );

    std::tie( decompressedSize, footer ) = inflateWrapper.readStream(
        reinterpret_cast<uint8_t*>( decompressedResult.data() + 1U ), dataToCompress.size() );
    REQUIRE_EQUAL( decompressedSize, dataToCompress.size() );
    REQUIRE( footer.has_value() );
    REQUIRE_EQUAL( inflateWrapper.tellCompressed(), compressedData.size() * BYTE_SIZE );
    REQUIRE( decompressedResult == expectedResult );
}


/**
 * After the last stream has been decoded, further readStream calls must neither throw nor return a footer.
 * This requires readHeader to reset the zlib stream even at the end of the file. Else, it would stay in the
 * DONE state and inflate would return Z_STREAM_END again without any progress.
 */
template<typename InflateWrapper>
void
testReadingPastEnd( const ContainerFormat containerFormat )
{
    const std::vector<std::byte> dataToCompress = { std::byte( 'A' ), std::byte( 'B' ) };
    const auto compressedData = compressWithZlib( dataToCompress, CompressionStrategy::DEFAULT,
                                                  /* dictionary */ {}, containerFormat );

    size_t headerSize{ 0 };
    auto fileType = FileType::DEFLATE;
    switch ( containerFormat )
    {
    case ContainerFormat::DEFLATE: headerSize = 0;  fileType = FileType::DEFLATE; break;
    case ContainerFormat::ZLIB:    headerSize = 2;  fileType = FileType::ZLIB;    break;
    case ContainerFormat::GZIP:    headerSize = 10; fileType = FileType::GZIP;    break;
    }

    auto fileReader = std::make_unique<SharedFileReader>(
        std::make_unique<BufferViewFileReader>( compressedData ) );
    gzip::BitReader bitReader( std::move( fileReader ) );
    bitReader.seek( static_cast<long long int>( headerSize * CHAR_BIT ) );
    InflateWrapper inflateWrapper( std::move( bitReader ) );
    inflateWrapper.setFileType( fileType );

    std::vector<std::byte> decompressedResult( 16, std::byte( 1 ) );
    auto [decompressedSize, footer] = inflateWrapper.readStream(
        reinterpret_cast<uint8_t*>( decompressedResult.data() ), decompressedResult.size() );
    REQUIRE_EQUAL( decompressedSize, dataToCompress.size() );
    REQUIRE( footer.has_value() );
    REQUIRE_EQUAL( inflateWrapper.tellCompressed(), compressedData.size() * BYTE_SIZE );

    for ( size_t i = 0; i < 3; ++i ) {
        try {
            std::tie( decompressedSize, footer ) = inflateWrapper.readStream(
                reinterpret_cast<uint8_t*>( decompressedResult.data() ), decompressedResult.size() );
            REQUIRE_EQUAL( decompressedSize, 0U );
            REQUIRE( !footer.has_value() );
            REQUIRE_EQUAL( inflateWrapper.tellCompressed(), compressedData.size() * BYTE_SIZE );
        } catch ( const std::exception& exception ) {
            std::cerr << "Reading past the end threw: " << exception.what() << "\n";
            REQUIRE( false );
        }
    }
}


/**
 * The compression helpers silently cast their sizes to 32-bit fields, which truncates inputs of 4 GiB or more.
 * They must reject such sizes instead of returning a valid stream for the wrong data.
 */
void
testCompressionRejectsOversizedInput()
{
    if ( std::numeric_limits<size_t>::max() <= std::numeric_limits<uint32_t>::max() ) {
        return;
    }

    std::array<uint8_t, 1> dummy{};
    const VectorView<uint8_t> oversized(
        dummy.data(), static_cast<size_t>( std::numeric_limits<uint32_t>::max() ) + 1U );

    bool threwLengthError{ false };
    try {
        (void)compressWithZlib( oversized );
    } catch ( const std::length_error& ) {
        threwLengthError = true;
    }
    REQUIRE( threwLengthError );

#ifdef LIBRAPIDARCHIVE_WITH_ISAL
    threwLengthError = false;
    try {
        (void)compressWithIsal( oversized );
    } catch ( const std::length_error& ) {
        threwLengthError = true;
    }
    REQUIRE( threwLengthError );
#endif
}


template<typename InflateWrapper>
void
testSmallReads( const std::filesystem::path& compressedFilePath,
                const std::filesystem::path& originalFilePath )
{
    /* Set up inflat wrapper on compressed file */
    gzip::BitReader bitReader(
        std::make_unique<SharedFileReader>(
            std::make_unique<StandardFileReader>( compressedFilePath ) ) );
    rapidgzip::gzip::readHeader( bitReader );
    InflateWrapper inflateWrapper( std::move( bitReader ) );

    /* Read original file data */
    const auto originalFileReader = std::make_unique<StandardFileReader>( originalFilePath );
    std::vector<uint8_t> originalData( originalFileReader->size().value() );
    const auto nBytesRead = originalFileReader->read( reinterpret_cast<char*>( originalData.data() ),
                                                      originalData.size() );
    REQUIRE_EQUAL( nBytesRead, originalData.size() );

    /* Decompress in steps of 1 B */
    std::vector<uint8_t> decompressedResult( originalData.size(), 3 );

    size_t decompressedSize{ 0 };
    std::optional<Footer> footer;
    for ( size_t i = 0; i < decompressedResult.size(); ++i ) {
        std::tie( decompressedSize, footer ) = inflateWrapper.readStream( decompressedResult.data() + i, 1 );
        /* While loop in case there are lots of empty gzip streams for some reason.
         * Pigz may insert empty streams when doing a full flush and BGZF has such an empty stream at
         * the file and as a kind of gzip-compatible magic bytes. */
        while ( footer && ( decompressedSize == 0 ) ) {
            const auto oldPosition = inflateWrapper.tellCompressed();
            std::tie( decompressedSize, footer ) = inflateWrapper.readStream(
                reinterpret_cast<uint8_t*>( decompressedResult.data() + i ), 1 );
            REQUIRE( oldPosition != inflateWrapper.tellCompressed() );
            if ( oldPosition == inflateWrapper.tellCompressed() ) {
                break;
            }
        }
        REQUIRE_EQUAL( decompressedSize, 1U );
    }

    REQUIRE( decompressedResult == originalData );
}


[[nodiscard]] std::vector<std::pair<size_t, size_t> >
getBlockOffsetsWithGzipReader( const std::filesystem::path& filePath )
{
    std::vector<std::pair<size_t, size_t> > blockOffsets;

    rapidgzip::GzipReader gzipReader{ std::make_unique<StandardFileReader>( filePath ) };
    while ( !gzipReader.eof() ) {
        gzipReader.read( -1, nullptr, std::numeric_limits<size_t>::max(),
                         static_cast<StoppingPoint>( StoppingPoint::END_OF_STREAM_HEADER
                                                     | StoppingPoint::END_OF_BLOCK ) );
        if ( gzipReader.currentDeflateBlock() && !gzipReader.currentDeflateBlock()->eos() ) {
            blockOffsets.emplace_back( gzipReader.tellCompressed(), gzipReader.tell() );
        }
    }
    blockOffsets.emplace_back( gzipReader.tellCompressed(), gzipReader.tell() );

    return blockOffsets;
}


[[nodiscard]] std::vector<std::pair<size_t, size_t> >
getBlockOffsets( const std::filesystem::path& filePath )
{
    using namespace rapidgzip;
    using Block = rapidgzip::deflate::Block</* Statistics */ true>;

    gzip::BitReader bitReader{ std::make_unique<StandardFileReader>( filePath ) };

    std::optional<gzip::Header> gzipHeader;
    Block block;

    size_t totalBytesRead = 0;
    size_t streamBytesRead = 0;

    CRC32Calculator crc32Calculator;

    std::vector<std::pair<size_t, size_t> > blockOffsets;

    while ( true ) {
        if ( !gzipHeader ) {
            const auto [header, error] = gzip::readHeader( bitReader );
            if ( error != Error::NONE ) {
                std::stringstream message;
                message << "Encountered error: " << toString( error ) << " while trying to read gzip header!";
                throw std::runtime_error( std::move( message ).str() );
            }

            streamBytesRead = 0;
            crc32Calculator.reset();
            gzipHeader = header;
            block.setInitialWindow();
        }

        const auto blockOffset = bitReader.tell();
        if ( const auto error = block.readHeader( bitReader ); error != Error::NONE ) {
            std::stringstream message;
            message << "Encountered error: " << toString( error ) << " while trying to read deflate header!";
            throw std::runtime_error( std::move( message ).str() );
        }

        const auto uncompressedBlockOffset = totalBytesRead;

        block.symbolTypes.literal = 0;
        block.symbolTypes.backreference = 0;

        while ( !block.eob() ) {
            const auto [buffers, error] = block.read( bitReader, std::numeric_limits<size_t>::max() );
            const auto nBytesRead = buffers.size();
            if ( error != Error::NONE ) {
                std::cerr << "Encountered error: " << toString( error ) << " while decompressing deflate block.\n";
            }
            totalBytesRead += nBytesRead;
            streamBytesRead += nBytesRead;

            for ( const auto& buffer : buffers.data ) {
                crc32Calculator.update( reinterpret_cast<const char*>( buffer.data() ), buffer.size() );
            }
        }

        /* Actual part we want. */
        blockOffsets.emplace_back( blockOffset, uncompressedBlockOffset );

        if ( block.isLastBlock() ) {
            const auto footer = gzip::readFooter( bitReader );

            if ( static_cast<uint32_t>( streamBytesRead ) != footer.uncompressedSize ) {
                std::stringstream message;
                message << "Mismatching size (" << static_cast<uint32_t>( streamBytesRead )
                        << " <-> footer: " << footer.uncompressedSize << ") for gzip stream!";
                throw std::runtime_error( std::move( message ).str() );
            }

            crc32Calculator.verify( footer.crc32 );
            gzipHeader = {};
        }

        if ( bitReader.eof() ) {
            blockOffsets.emplace_back( bitReader.tell(), totalBytesRead );
            break;
        }
    }

    return blockOffsets;
}


template<typename InflateWrapper>
void
testSmallReadsUntilOffset( const std::filesystem::path& compressedFilePath,
                           const std::filesystem::path& originalFilePath )
{
    /* Collect all deflate block offsets. */
    const auto blockOffsets = getBlockOffsets( compressedFilePath );

    gzip::BitReader compressedBitReader(
        std::make_unique<SharedFileReader>(
            std::make_unique<StandardFileReader>( compressedFilePath ) ) );

    /* Read original file data */
    const auto originalFileReader = std::make_unique<StandardFileReader>( originalFilePath );
    std::vector<uint8_t> originalData( originalFileReader->size().value() );
    const auto nBytesRead = originalFileReader->read( reinterpret_cast<char*>( originalData.data() ),
                                                      originalData.size() );
    REQUIRE_EQUAL( nBytesRead, originalData.size() );

    for ( size_t i = 0; i + 1 < blockOffsets.size(); ++i ) {
        /* Set up inflate wrapper on compressed file */
        auto bitReader = compressedBitReader;
        bitReader.seek( blockOffsets[i].first );
        InflateWrapper inflateWrapper( std::move( bitReader ), blockOffsets[i + 1].first );

        /* Initialize the window */
        const auto windowStart = blockOffsets[i].second >= deflate::MAX_WINDOW_SIZE
                                 ? blockOffsets[i].second - deflate::MAX_WINDOW_SIZE
                                 : 0;
        inflateWrapper.setWindow( VectorView<uint8_t>( originalData.data() + windowStart,
                                                       originalData.data() + blockOffsets[i].second ) );

        const std::vector<uint8_t> expectedResult( originalData.data() + blockOffsets[i].second,
                                                   originalData.data() + blockOffsets[i + 1].second );

        /* Decompress in steps of 1 B */
        std::vector<uint8_t> decompressedResult( expectedResult.size(), 3U );

        size_t decompressedSize{ 0 };
        std::optional<Footer> footer;
        for ( size_t j = 0; j < decompressedResult.size(); ++j ) {
            std::tie( decompressedSize, footer ) = inflateWrapper.readStream( decompressedResult.data() + j, 1U );
            /* While loop in case there are lots of empty gzip streams for some reason.
             * Pigz may insert empty streams when doing a full flush and BGZF has such an empty stream at
             * the file and as a kind of gzip-compatible magic bytes. */
            while ( footer && ( decompressedSize == 0 ) ) {
                const auto oldPosition = inflateWrapper.tellCompressed();
                std::tie( decompressedSize, footer ) = inflateWrapper.readStream(
                    reinterpret_cast<uint8_t*>( decompressedResult.data() + j ), 1U );
                REQUIRE( oldPosition != inflateWrapper.tellCompressed() );
                if ( oldPosition == inflateWrapper.tellCompressed() ) {
                    break;
                }
            }
            REQUIRE_EQUAL( decompressedSize, 1U );
            if ( decompressedSize != 1U ) {
                std::cerr << "  Tried reading the compressed range: [" << blockOffsets[i].first << ", "
                          << blockOffsets[i + 1].first << "), decompressed range: [" << blockOffsets[i].second << ", "
                          << blockOffsets[i + 1].second << "]. Already read " << j << " B.\n";
            }
        }

        REQUIRE( decompressedResult == expectedResult );
    }
}


void
compareBlockOffsets( const std::vector<std::pair<size_t, size_t> >& blockOffsets1,
                     const std::vector<std::pair<size_t, size_t> >& blockOffsets2 )
{
    REQUIRE_EQUAL( blockOffsets1.size(), blockOffsets2.size() );
    REQUIRE( blockOffsets1.size() > 0 );  // this is true even for an empty stream
    REQUIRE( blockOffsets1 == blockOffsets2 );
    if ( blockOffsets1 != blockOffsets2 ) {
        std::cerr << "Block offsets:\n";
        for ( size_t i = 0; i < std::max( blockOffsets1.size(), blockOffsets2.size() ); ++i ) {
            if ( i < blockOffsets1.size() ) {
                std::cerr << "    first  : " << blockOffsets1[i].first << " b -> " << blockOffsets1[i].second << " B\n";
            }
            if ( i < blockOffsets2.size() ) {
                std::cerr << "    second : " << blockOffsets2[i].first << " b -> " << blockOffsets2[i].second << " B\n";
            }
        }
    }
}


void
testGetBlockOffsets( const std::filesystem::path& compressedFilePath )
{
    const auto blockOffsets = getBlockOffsets( compressedFilePath );
    const auto blockOffsetsGzipReader = getBlockOffsetsWithGzipReader( compressedFilePath );
    compareBlockOffsets( blockOffsets, blockOffsetsGzipReader );
}


template<typename InflateWrapper>
void
testSmallBuffers()
{
    /* As there are 4 symbols, 2 bits per symbol should suffice and as the data is random, almost no backreferences
     * should be viable. This leads to a compression ratio of ~4, which is large enough for splitting and benign
     * enough to have multiple chunks with fairly little uncompressed data. */
    constexpr auto DNA_SYMBOLS = "ACGT"sv;
    std::vector<std::byte> allowedSymbols( DNA_SYMBOLS.size() );
    std::transform( DNA_SYMBOLS.begin(), DNA_SYMBOLS.end(), allowedSymbols.begin(),
                    [] ( const auto c ) { return static_cast<std::byte>( c ); } );

    const auto randomDNA = createRandomData( 16_Ki, allowedSymbols );
    const auto compressedRandomDNA = compressWithZlib( randomDNA, CompressionStrategy::HUFFMAN_ONLY );

    /* Decode 1 B per call. */
    {
        auto fileReader = std::make_unique<SharedFileReader>(
            std::make_unique<BufferViewFileReader>( compressedRandomDNA ) );
        gzip::BitReader bitReader( std::move( fileReader ) );
        bitReader.seek( 10 * CHAR_BIT );  // Deflate wrapper expects to start at deflate block
        InflateWrapper inflateWrapper( std::move( bitReader ) );

        std::vector<std::byte> decompressedResult( randomDNA.size() );
        for ( size_t i = 0; i < decompressedResult.size(); ++i ) {
            auto [decompressedSize, footer] = inflateWrapper.readStream(
                reinterpret_cast<uint8_t*>( decompressedResult.data() + i ), 1U );
            REQUIRE_EQUAL( decompressedSize, 1U );
        }

        REQUIRE( decompressedResult == randomDNA );
    }
}


#ifdef LIBRAPIDARCHIVE_WITH_ISAL
/**
 * ISA-L's stateless output bound is input + 5 bytes per 65535-byte stored block. The old input + 1000
 * estimate overflowed the output buffer for incompressible input above ~13.1 MiB and returned
 * STATELESS_OVERFLOW. 16 MiB of random data forces stored blocks and exercises that bound.
 */
void
testCompressIncompressibleWithIsal()
{
    std::vector<uint8_t> data( 16U * 1024U * 1024U );
    std::mt19937_64 randomEngine;
    for ( auto& byte : data ) {
        byte = static_cast<uint8_t>( randomEngine() );
    }

    const auto compressed = compressWithIsal( data );
    const auto decompressed = inflateWithIsal<std::vector<uint8_t> >( compressed, data.size(), FileType::GZIP );
    REQUIRE( decompressed == data );
}
#endif


/**
 * A gzip header that is cut after any of its fields must not be reported as a complete header. Otherwise,
 * the header bytes are parsed as raw deflate and produce a misleading error, or even wrong data.
 */
template<typename InflateWrapper>
void
testIncompleteHeader()
{
    /* FNAME is set, the name is one byte, followed by a minimal deflate block start. */
    const std::vector<uint8_t> full = {
        0x1F, 0x8B, 0x08, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 'a', 0x00, 0x03, 0x00,
    };
    constexpr size_t HEADER_SIZE = 12;

    for ( size_t size = 0; size <= HEADER_SIZE; ++size ) {
        const std::vector<uint8_t> truncated( full.begin(), full.begin() + static_cast<std::ptrdiff_t>( size ) );
        gzip::BitReader bitReader( std::make_unique<BufferViewFileReader>( truncated ) );
        InflateWrapper inflateWrapper( std::move( bitReader ), truncated.size() * BYTE_SIZE );
        inflateWrapper.setFileType( FileType::GZIP );
        inflateWrapper.setStartWithHeader( true );

        std::vector<uint8_t> output( 64 );
        bool threwEndOfFile{ false };
        size_t decompressedSize{ 0 };
        try {
            std::tie( decompressedSize, std::ignore ) =
                inflateWrapper.readStream( output.data(), output.size() );
        } catch ( const EndOfFileReached& ) {
            threwEndOfFile = true;
        }

        if ( size == 0 ) {
            REQUIRE( !threwEndOfFile );
            REQUIRE_EQUAL( decompressedSize, 0U );
        } else {
            if ( !threwEndOfFile ) {
                std::cerr << "Header cut to " << size << " B was not reported as incomplete!\n";
            }
            REQUIRE( threwEndOfFile );
        }
    }
}


/**
 * Truncating a gzip file in the middle of the deflate stream must not be reported as a successful decode.
 * Both wrappers must throw instead of returning the partial output as a normal end of the buffer.
 */
template<typename InflateWrapper>
void
testRejectsMidStreamTruncation( const std::filesystem::path& rootFolder )
{
    const auto encoded = readFile<std::vector<uint8_t> >( rootFolder / "base64-32KiB.gz" );
    REQUIRE( encoded.size() > 24000 );

    size_t headerBytes{ 0 };
    {
        gzip::BitReader bitReader( std::make_unique<BufferViewFileReader>( encoded ) );
        REQUIRE_EQUAL( gzip::readHeader( bitReader ).second, Error::NONE );
        REQUIRE_EQUAL( bitReader.tell() % BYTE_SIZE, uintmax_t{ 0 } );
        headerBytes = static_cast<size_t>( bitReader.tell() / BYTE_SIZE );
    }

    /* Both early cuts, which leave only a few deflate bytes, and late cuts, which remove most of the stream,
     * used to return a successful partial decode from the ISA-l wrapper. Keep the header intact so that the
     * early cuts really are mid-deflate truncations. */
    std::vector<size_t> truncatedSizes;
    for ( const auto deflateBytes : { 1U, 2U, 3U, 4U, 6U, 10U, 24U, 64U, 256U, 1024U } ) {
        truncatedSizes.emplace_back( headerBytes + deflateBytes );
    }
    for ( const auto bytesToCut : { 50U, 200U, 1000U, 4000U, 8000U, 12000U, 16000U, 20000U, 24000U } ) {
        truncatedSizes.emplace_back( encoded.size() - bytesToCut );
    }

    for ( const auto truncatedSize : truncatedSizes ) {
        const auto truncated = std::vector<uint8_t>(
            encoded.begin(), encoded.begin() + static_cast<std::ptrdiff_t>( truncatedSize ) );
        REQUIRE( truncatedSize > headerBytes );

        gzip::BitReader bitReader( std::make_unique<BufferViewFileReader>( truncated ) );
        REQUIRE_EQUAL( gzip::readHeader( bitReader ).second, Error::NONE );
        InflateWrapper inflateWrapper( std::move( bitReader ), truncated.size() * BYTE_SIZE );
        inflateWrapper.setFileType( FileType::GZIP );

        std::vector<uint8_t> output( 4_Ki );
        bool threw{ false };
        try {
            for ( size_t i = 0; i < 100; ++i ) {
                const auto [decompressedSize, footer] = inflateWrapper.readStream( output.data(), output.size() );
                if ( ( decompressedSize == 0 ) && !footer ) {
                    break;
                }
            }
        } catch ( const std::exception& ) {
            threw = true;
        }
        if ( !threw ) {
            std::cerr << "Truncating to " << truncatedSize << " B did not throw!\n";
        }
        REQUIRE( threw );
    }
}


#ifdef LIBRAPIDARCHIVE_WITH_ISAL
void
testStoppingPoints()
{
    /* As there are 4 symbols, 2 bits per symbol should suffice and as the data is random, almost no backreferences
     * should be viable. This leads to a compression ratio of ~4, which is large enough for splitting and benign
     * enough to have multiple chunks with fairly little uncompressed data. */
    constexpr auto DNA_SYMBOLS = "ACGT"sv;
    std::vector<std::byte> allowedSymbols( DNA_SYMBOLS.size() );
    std::transform( DNA_SYMBOLS.begin(), DNA_SYMBOLS.end(), allowedSymbols.begin(),
                    [] ( const auto c ) { return static_cast<std::byte>( c ); } );

    const auto randomDNA = createRandomData( 128_Ki, allowedSymbols );
    const auto compressedRandomDNA = compressWithZlib( randomDNA, CompressionStrategy::HUFFMAN_ONLY );

    const auto stoppingPoints = static_cast<StoppingPoint>( StoppingPoint::END_OF_BLOCK |
                                                            StoppingPoint::END_OF_BLOCK_HEADER );
    std::unordered_map<StoppingPoint, std::vector<size_t> > offsetsWithGzipReader;
    std::unordered_map<StoppingPoint, std::vector<size_t> > offsetsWithIsalWrapper;

    /* Get offsets with GzipReader */
    {
        std::vector<char> decompressedResult( randomDNA.size() );
        rapidgzip::GzipReader gzipReader( std::make_unique<BufferViewFileReader>( compressedRandomDNA ) );
        size_t lastCompressedOffset{ 0 };
        while ( true ) {
            const auto nBytesRead = gzipReader.read( -1, decompressedResult.data(), decompressedResult.size(),
                                                     stoppingPoints );

            const auto offset = gzipReader.tellCompressed();
            if ( ( nBytesRead == 0 ) && ( offset <= lastCompressedOffset ) ) {
                break;
            }
            lastCompressedOffset = offset;

            if ( gzipReader.currentPoint() && testFlags( *gzipReader.currentPoint(), stoppingPoints ) ) {
                offsetsWithGzipReader[*gzipReader.currentPoint()].emplace_back( offset );
            }

            if ( gzipReader.currentPoint() ) {
                std::cerr << toString( *gzipReader.currentPoint() ) << " @ " << offset << "\n";
            } else {
                std::cerr << "? @ " << offset << "\n";
            }
        }
        std::cerr << "\n";
    }

    /* Decode 10 B per call. */
    {
        auto fileReader = std::make_unique<SharedFileReader>(
            std::make_unique<BufferViewFileReader>( compressedRandomDNA ) );
        gzip::BitReader bitReader( std::move( fileReader ) );
        bitReader.seek( 10 * CHAR_BIT );  // Deflate wrapper expects to start at deflate block
        IsalInflateWrapper inflateWrapper( std::move( bitReader ) );

        inflateWrapper.setStoppingPoints( stoppingPoints );

        std::vector<std::byte> decompressedResult( randomDNA.size() );
        for ( size_t i = 0; i < decompressedResult.size(); ) {
            const auto nBytesToDecompress = std::min<size_t>( 1000U, decompressedResult.size() - i );
            auto [decompressedSize, footer] = inflateWrapper.readStream(
                reinterpret_cast<uint8_t*>( decompressedResult.data() + i ),
                nBytesToDecompress );

            if ( inflateWrapper.stoppedAt() == StoppingPoint::NONE ) {
                REQUIRE_EQUAL( decompressedSize, nBytesToDecompress );
            } else {
                REQUIRE( decompressedSize <= nBytesToDecompress );
            }

            if ( inflateWrapper.stoppedAt() != StoppingPoint::NONE ) {
                offsetsWithIsalWrapper[inflateWrapper.stoppedAt()].emplace_back( inflateWrapper.tellCompressed() );
            }

            if ( inflateWrapper.stoppedAt() != StoppingPoint::NONE ) {
                std::cerr << toString( inflateWrapper.stoppedAt() ) << " @ " << inflateWrapper.tellCompressed();
                if ( const auto compressionType = inflateWrapper.compressionType(); compressionType ) {
                    std::cerr << " type: " << toString( *compressionType ) << "\n";
                } else {
                    std::cerr << "\n";
                }
            }

            i += decompressedSize;
        }

        if ( decompressedResult != randomDNA ) {
            std::cerr << std::string_view( reinterpret_cast<const char*>( decompressedResult.data() ),
                                           decompressedResult.size() );
            std::cerr << "\n\nshould be:\n\n";
            std::cerr << std::string_view( reinterpret_cast<const char*>( randomDNA.data() ), randomDNA.size() );
            std::cerr << "\n";

            for ( size_t i = 0; i < randomDNA.size(); ++i ) {
                std::cerr << static_cast<char>( decompressedResult[i] );
                if ( decompressedResult[i] != randomDNA[i] ) {
                    std::cerr << "[" << static_cast<char>( randomDNA[i] ) << "]";
                }
            }
            std::cerr << "\n";
        }

        REQUIRE( decompressedResult == randomDNA );
    }

    REQUIRE_EQUAL( offsetsWithGzipReader.size(), offsetsWithIsalWrapper.size() );
    REQUIRE( offsetsWithGzipReader == offsetsWithIsalWrapper );
}
#endif


template<typename InflateWrapper>
void
testInflateWrapper( const std::filesystem::path& rootFolder )
{
    static constexpr auto GZIP_FILE_NAMES = {
        "empty",
        "1B",
        "256B-extended-ASCII-table-in-utf8-dynamic-Huffman",
        "256B-extended-ASCII-table-uncompressed",
        "32A-fixed-Huffman",
        "base64-32KiB",
        "base64-256KiB",
        "dolorem-ipsum.txt",
        "numbers-10,65-90",
        "random-128KiB",
        "zeros",
    };

    for ( const auto& extension : { ".bgz"s, ".gz"s, ".igz"s, ".migz"s, ".pgzf"s, ".pigz"s } ) {
        for ( const auto* const fileName : GZIP_FILE_NAMES ) {
            std::cerr << "Testing with " << fileName + extension << "\n";
            const auto compressedFilePath = rootFolder / ( fileName + extension );
            if ( std::filesystem::file_size( compressedFilePath ) == 0 ) {
                continue;
            }

            testSmallReads<InflateWrapper>( compressedFilePath, rootFolder / fileName );
            testSmallReadsUntilOffset<InflateWrapper>( compressedFilePath, rootFolder / fileName );
            testGetBlockOffsets( compressedFilePath );
        }
    }

    testMultiGzipStream<InflateWrapper>();
    testEmptyStoredGzipStream<InflateWrapper>();
    testReadingPastEnd<InflateWrapper>( ContainerFormat::DEFLATE );
    testReadingPastEnd<InflateWrapper>( ContainerFormat::ZLIB );
    testReadingPastEnd<InflateWrapper>( ContainerFormat::GZIP );
    testEmptyGzipStreamPlacement<InflateWrapper>();
    testEmptyStoredZlibStream<InflateWrapper>();
    testEmptyInitialWindow<InflateWrapper>( rootFolder );
    testEmptyInputHeader<InflateWrapper>();
    testInvalidZlibHeader<InflateWrapper>();
    testZlibFooter<InflateWrapper>( rootFolder );
    testNoProgressAfterStreamEnd<InflateWrapper>();
    testGettingFooter<InflateWrapper>();
}


/**
 * A gzip header with a field longer than the wrapper's refill buffer must be parsed across multiple refills.
 */
template<typename InflateWrapper>
void
testLongGzipHeader()
{
    const std::vector<uint8_t> expected{ 'A', 'B', 'C', 'D' };
    const auto deflate = compressWithZlib( expected, CompressionStrategy::DEFAULT, {}, ContainerFormat::DEFLATE );
    constexpr size_t NAME_SIZE = 300000U;

    std::vector<uint8_t> gzip{ 0x1F, 0x8B, 0x08, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03 };
    gzip.insert( gzip.end(), NAME_SIZE, 'a' );
    gzip.push_back( 0 );
    gzip.insert( gzip.end(), deflate.begin(), deflate.end() );
    const auto checksum = rapidgzip::crc32( expected.data(), expected.size() );
    for ( size_t i = 0; i < 4; ++i ) {
        gzip.push_back( static_cast<uint8_t>( checksum >> ( 8 * i ) ) );
    }
    for ( size_t i = 0; i < 4; ++i ) {
        gzip.push_back( static_cast<uint8_t>( expected.size() >> ( 8 * i ) ) );
    }

    auto fileReader = std::make_unique<SharedFileReader>(
        std::make_unique<BufferViewFileReader>( gzip ) );
    gzip::BitReader bitReader( std::move( fileReader ) );
    InflateWrapper inflateWrapper( std::move( bitReader ), gzip.size() * BYTE_SIZE );
    inflateWrapper.setFileType( FileType::GZIP );
    inflateWrapper.setStartWithHeader( true );

    std::vector<uint8_t> decoded;
    std::array<uint8_t, 64> buffer{};
    std::optional<Footer> footer;
    for ( size_t i = 0; i < 100; ++i ) {
        const auto [nBytesRead, readFooter] = inflateWrapper.readStream( buffer.data(), buffer.size() );
        decoded.insert( decoded.end(), buffer.begin(),
                        buffer.begin() + static_cast<std::ptrdiff_t>( nBytesRead ) );
        if ( readFooter ) {
            footer = readFooter;
            break;
        }
        if ( nBytesRead == 0 ) {
            break;
        }
    }
    REQUIRE( footer.has_value() );
    REQUIRE_EQUAL( decoded, expected );
    REQUIRE_EQUAL( inflateWrapper.tellCompressed(), gzip.size() * BYTE_SIZE );
}


int
main( int    argc,
      char** argv )
{
    if ( argc == 0 ) {
        std::cerr << "Expected at least the launch command as the first argument!\n";
        return 1;
    }

    const std::string binaryFilePath( argv[0] );
    std::string binaryFolder = ".";
    if ( const auto lastSlash = binaryFilePath.find_last_of( '/' ); lastSlash != std::string::npos ) {
        binaryFolder = std::string( binaryFilePath.begin(),
                                    binaryFilePath.begin() + static_cast<std::string::difference_type>( lastSlash ) );
    }
    const auto rootFolder =
        findParentFolderContaining( binaryFolder, "src/tests/data/base64-256KiB.bgz" ) / "src" / "tests" / "data";

#ifdef LIBRAPIDARCHIVE_WITH_ISAL
    testStoppingPoints();
    testSmallBuffers<IsalInflateWrapper>();
    testCompressIncompressibleWithIsal();
    testIncompleteHeader<IsalInflateWrapper>();
    testRejectsMidStreamTruncation<IsalInflateWrapper>( rootFolder );
#endif
    testSmallBuffers<ZlibInflateWrapper>();
    testIncompleteHeader<ZlibInflateWrapper>();
    testRejectsMidStreamTruncation<ZlibInflateWrapper>( rootFolder );

    testGzipHeaderSkip();
    testCompressionRejectsOversizedInput();
    testLongGzipHeader<ZlibInflateWrapper>();
#ifdef LIBRAPIDARCHIVE_WITH_ISAL
    testLongGzipHeader<IsalInflateWrapper>();
#endif

#ifdef LIBRAPIDARCHIVE_WITH_ISAL
    std::cerr << "\n== Testing IsalInflateWrapper ==\n";
    testInflateWrapper<IsalInflateWrapper>( rootFolder );
#endif
    std::cerr << "\n== Testing ZlibInflateWrapper ==\n";
    testInflateWrapper<ZlibInflateWrapper>( rootFolder );

    std::cout << "Tests successful: " << ( gnTests - gnTestErrors ) << " / " << gnTests << "\n";

    return gnTestErrors == 0 ? 0 : 1;
}
