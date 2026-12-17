#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include <core/common.hpp>
#include <core/TestHelpers.hpp>
#include <filereader/Buffered.hpp>
#include <filereader/BufferView.hpp>
#include <filereader/Standard.hpp>
#include <indexed_bzip2/BZ2Reader.hpp>
#include <rapidgzip/gzip/GzipReader.hpp>
#include <rapidgzip/gzip/format.hpp>
#include <rapidgzip/gzip/zlib.hpp>
#include <rapidgzip/rapidgzip.hpp>


using namespace rapidgzip;


// *INDENT-OFF*
const std::vector<uint8_t> NANO_SAMPLE_GZIP = {
    /*          ID1   ID2   CM    FLG  [       MTIME        ]     XFL   OS   [      FNAME = "nano"      ]  <Deflate */
    /* 0x00 */ 0x1F, 0x8B, 0x08, 0x08, 0xF5, 0x04, 0xDB, 0x61,   0x02, 0x03, 0x6E, 0x61, 0x6E, 0x6F, 0x00, 0x05,
    /* 0x10 */ 0xC1, 0xDD, 0x0E, 0x82, 0x20, 0x18, 0x00, 0xD0,   0xFB, 0x5E, 0x46, 0x92, 0x50, 0xB9, 0x94, 0xD8,
    /* 0x20 */ 0x6A, 0x96, 0x21, 0xD6, 0x4C, 0xB9, 0x54, 0xF4,   0x63, 0xFE, 0xA4, 0x86, 0x6E, 0xE6, 0xD3, 0x77,
    /* 0x30 */ 0x8E, 0xC5, 0x42, 0x51, 0x3C, 0xE8, 0xF9, 0x54,   0x7D, 0xD6, 0x46, 0x54, 0x04, 0xD6, 0x6F, 0x8A,
    /* 0x40 */ 0xB4, 0xF4, 0xB9, 0xF3, 0xCE, 0xAE, 0x2C, 0xB7,   0x2F, 0xD0, 0xA1, 0xB7, 0xA3, 0xA6, 0xD8, 0xF9,
    /* 0x50 */ 0xE5, 0x9C, 0x73, 0xE8, 0xEB, 0x3B, 0xA2, 0xDB,   0xE4, 0x2C, 0x95, 0xFB, 0xF4, 0xB2, 0x36, 0xC2,
    /* 0x60 */ 0xC7, 0x64, 0x54, 0x3F, 0x30, 0x2C, 0xE9, 0x0F,   0x6A, 0xD1, 0x4A, 0x78, 0x13, 0xD9, 0xAC, 0x0F,
    /* 0x70 */ 0xB4, 0x78, 0x0C, 0x36, 0x66, 0x8A, 0xDA, 0xA0,   0x93, 0xB3, 0xCB, 0x6E, 0x6E, 0x4D, 0xB8, 0x09,
    /* 0x80 */ 0xF1, 0x18, 0xB5, 0x25, 0xC3, 0x32, 0x8D, 0x7D,   0x30, 0x41, 0x47, 0xFE, 0x36, 0xC3, 0xC5, 0x28,
    /* 0x90 */ 0x80, 0x00, 0x00, 0x00
};
// *INDENT-ON*


const std::string_view NANO_SAMPLE_DECODED{
    "s3OZ93mdq4cnufOc5gurR0dQ7D/WVHBXsTgdA6z0fYzDGCXDgleL09xp/tc2S6VjJ31PoZyghBPl\n"
    "ZtdZO6p5xs7g9YNmsMBZ9s8kQq2BK2e5DhA3oJjbB3QRM7gh8k5"
};


[[nodiscard]] std::pair<std::vector<char>, std::vector<char> >
duplicateNanoStream( size_t multiples )
{
    std::vector<char> encoded( NANO_SAMPLE_GZIP.size() * multiples );
    for ( size_t i = 0; i < multiples; ++i ) {
        std::copy( NANO_SAMPLE_GZIP.begin(), NANO_SAMPLE_GZIP.end(),
                   encoded.begin() + static_cast<std::ptrdiff_t>( i * NANO_SAMPLE_GZIP.size() ) );
    }

    std::vector<char> decoded( NANO_SAMPLE_DECODED.size() * multiples );
    for ( size_t i = 0; i < multiples; ++i ) {
        std::copy( NANO_SAMPLE_DECODED.begin(), NANO_SAMPLE_DECODED.end(),
                   decoded.begin() + static_cast<std::ptrdiff_t>( i * NANO_SAMPLE_DECODED.size() ) );
    }

    return { encoded, decoded };
}


void
testSerialDecoderNanoSample()
{
    const std::vector<char> signedData( NANO_SAMPLE_GZIP.begin(), NANO_SAMPLE_GZIP.end() );
    GzipReader gzipReader( std::make_unique<BufferedFileReader>( signedData ) );
    gzipReader.setCRC32Enabled( true );

    std::vector<char> result( NANO_SAMPLE_DECODED.size() + 10, 0 );
    const auto nBytesDecoded = gzipReader.read( -1, result.data(), result.size() );
    REQUIRE_EQUAL( nBytesDecoded, NANO_SAMPLE_DECODED.size() );
    REQUIRE( std::equal( NANO_SAMPLE_DECODED.begin(), NANO_SAMPLE_DECODED.end(), result.begin() ) );
}


void
testSerialDecoderNanoSample( size_t multiples,
                             size_t bufferSize )
{
    const auto [encoded, decoded] = duplicateNanoStream( multiples );

    GzipReader gzipReader( std::make_unique<BufferedFileReader>( encoded ) );
    gzipReader.setCRC32Enabled( true );

    std::vector<char> result( bufferSize, 0 );
    size_t totalBytesDecoded = 0;
    while ( !gzipReader.eof() ) {
        const auto nBytesDecoded = gzipReader.read( -1, result.data(), result.size() );
        if ( nBytesDecoded < result.size() ) {
            REQUIRE_EQUAL( nBytesDecoded, decoded.size() % bufferSize );
        }
        REQUIRE( std::equal( result.begin(), result.begin() + nBytesDecoded, decoded.begin() + totalBytesDecoded ) );
        totalBytesDecoded += nBytesDecoded;
    }
}


void
testSerialDecoderNanoSampleStoppingPoints()
{
    const auto multiples = 2;
    const auto [encoded, decoded] = duplicateNanoStream( multiples );

    const auto collectStoppingPoints =
        [&encoded2 = encoded, &decoded2 = decoded] ( StoppingPoint stoppingPoint )
        {
            std::vector<size_t> offsets;
            std::vector<size_t> compressedOffsets;

            GzipReader gzipReader( std::make_unique<BufferedFileReader>( encoded2 ) );
            gzipReader.setCRC32Enabled( true );

            std::vector<char> result( decoded2.size(), 0 );
            size_t totalBytesDecoded = 0;
            while ( !gzipReader.eof() ) {
                const auto nBytesDecoded = gzipReader.read( -1, result.data(), result.size(), stoppingPoint );
                REQUIRE( std::equal( result.begin(), result.begin() + nBytesDecoded,
                                     decoded2.begin() + totalBytesDecoded ) );
                totalBytesDecoded += nBytesDecoded;

                offsets.emplace_back( gzipReader.tell() );
                compressedOffsets.emplace_back( gzipReader.tellCompressed() );
            }

            return std::make_pair( offsets, compressedOffsets );
        };

    {
        const auto [offsets, compressedOffsets] = collectStoppingPoints( StoppingPoint::NONE );
        REQUIRE_EQUAL( offsets, std::vector<size_t>( { decoded.size() } ) );
        REQUIRE( compressedOffsets == std::vector<size_t>( { encoded.size() * 8 } ) );
    }

    {
        const auto [offsets, compressedOffsets] = collectStoppingPoints( StoppingPoint::END_OF_STREAM );
        REQUIRE_EQUAL( offsets, std::vector<size_t>( { NANO_SAMPLE_DECODED.size(), decoded.size() } ) );
        REQUIRE( compressedOffsets == std::vector<size_t>( { NANO_SAMPLE_GZIP.size() * 8, encoded.size() * 8 } ) );
    }

    {
        const auto [offsets, compressedOffsets] =
            collectStoppingPoints( StoppingPoint::END_OF_STREAM_HEADER );
        REQUIRE( offsets == std::vector<size_t>( { 0, NANO_SAMPLE_DECODED.size(), decoded.size() } ) );
        REQUIRE( compressedOffsets == std::vector<size_t>( { 15UL * 8UL, ( NANO_SAMPLE_GZIP.size() + 15 ) * 8,
                                                             encoded.size() * 8 } ) );
    }

    {
        const auto [offsets, compressedOffsets] =
            collectStoppingPoints( StoppingPoint::END_OF_BLOCK_HEADER );
        REQUIRE( offsets == std::vector<size_t>( { 0, NANO_SAMPLE_DECODED.size(), decoded.size() } ) );
        REQUIRE( compressedOffsets == std::vector<size_t>( { 15 * 8 + 270, ( NANO_SAMPLE_GZIP.size() + 15 ) * 8 + 270,
                                                             encoded.size() * 8 } ) );
    }

    {
        const auto [offsets, compressedOffsets] =
            collectStoppingPoints( StoppingPoint::END_OF_BLOCK );
        REQUIRE( offsets == std::vector<size_t>( { NANO_SAMPLE_DECODED.size(), decoded.size(), decoded.size() } ) );
        constexpr auto FOOTER_SIZE = 8;
        REQUIRE( compressedOffsets == std::vector<size_t>( { ( NANO_SAMPLE_GZIP.size() - FOOTER_SIZE ) * 8,
                                                             ( encoded.size() - FOOTER_SIZE ) * 8,
                                                             encoded.size() * 8 } ) );
    }
}


void
testSerialDecoder( std::filesystem::path const& decodedFilePath,
                   std::filesystem::path const& encodedFilePath,
                   size_t                const  bufferSize )
{
    std::vector<char> decodedBuffer( bufferSize );
    std::vector<char> buffer( bufferSize );

    const auto decodeFileSize = std::filesystem::file_size( decodedFilePath );
    std::ifstream decodedFile( decodedFilePath, std::ios_base::in | std::ios_base::binary );

    GzipReader gzipReader( std::make_unique<StandardFileReader>( encodedFilePath ) );
    gzipReader.setCRC32Enabled( true );

    size_t totalBytesDecoded{ 0 };
    while ( !gzipReader.eof() ) {
        const auto nBytesRead = gzipReader.read( -1, buffer.data(), buffer.size() );
        buffer.resize( nBytesRead );
        if ( nBytesRead == 0 ) {
            REQUIRE( gzipReader.eof() );
            break;
        }

        /* Compare with ground truth. */
        if ( totalBytesDecoded > decodeFileSize ) {
            REQUIRE( totalBytesDecoded <= decodeFileSize );
            return;
        }
        decodedBuffer.resize( std::min( bufferSize, decodeFileSize - totalBytesDecoded ) );
        decodedFile.read( decodedBuffer.data(), decodedBuffer.size() );
        REQUIRE( !decodedFile.fail() );
        if ( decodedFile.fail() ) {
            std::cerr << "Failed to read from decoded ground-truth " << decodedFilePath.filename()
                      << " with buffer size " << bufferSize << " after decoding " << formatBytes( nBytesRead )
                      << " gcount: " << decodedFile.gcount() << "\n";
            return;
        }
        REQUIRE( static_cast<size_t>( decodedFile.gcount() ) == buffer.size() );

        REQUIRE( std::equal( buffer.begin(), buffer.end(), decodedBuffer.begin() ) );
        if ( !std::equal( buffer.begin(), buffer.end(), decodedBuffer.begin() ) ) {
            for ( size_t i = 0; i < buffer.size(); ++i ) {
                if ( buffer[i] != decodedBuffer[i] ) {
                    std::cerr << "Decoded contents differ at position " << i << " B: "
                              << buffer[i] << " != " << decodedBuffer[i] << " ("
                              << (int)buffer[i] << " != " << (int)decodedBuffer[i] << ") while decoding "
                              << decodedFilePath << " with buffer size " << bufferSize << "\n";
                    break;
                }
            }
        }

        totalBytesDecoded += buffer.size();
    }

    REQUIRE_EQUAL( totalBytesDecoded, std::filesystem::file_size( decodedFilePath ) );
    std::cerr << "Decoded " << encodedFilePath.filename() << " with buffer size " << bufferSize << "\n";
}


void
testTwoStagedDecoding( const std::string& encodedFilePath,
                       const std::string& decodedFilePath )
{
    /* Read first deflate block so that we can try decoding from the second one. */
    GzipReader gzipReader{ std::make_unique<StandardFileReader>( encodedFilePath ) };
    gzipReader.setCRC32Enabled( true );
    std::vector<char> decompressed( 1_Mi );
    const auto firstBlockSize = gzipReader.read( -1, decompressed.data(), decompressed.size(),
                                                 StoppingPoint::END_OF_BLOCK );
    decompressed.resize( firstBlockSize );
    /* empty.migz and empty.pgzf are 0B and actually invalid gzip files, but except
     * for this check everything works, so why not test with them. */
    if ( std::filesystem::file_size( encodedFilePath ) > 0 ) {
        REQUIRE( gzipReader.currentPoint() == StoppingPoint::END_OF_BLOCK );
    }

    /* Save all information required for seeking directly to second block. */
    const auto secondBlockOffset = gzipReader.tellCompressed();
    std::array<std::uint8_t, deflate::MAX_WINDOW_SIZE> lastWindow{};
    const auto sizeToCopy = std::min( lastWindow.size(), decompressed.size() );
    std::memcpy( lastWindow.data() + lastWindow.size() - sizeToCopy,
                 decompressed.data() + decompressed.size() - sizeToCopy,
                 sizeToCopy );

    gzipReader.read( -1, nullptr, std::numeric_limits<size_t>::max(), StoppingPoint::ALL );
    if ( gzipReader.currentPoint() != StoppingPoint::END_OF_BLOCK_HEADER ) {
        /* Ignore files with only one block for this test. */
        return;
    }

    std::cout << "Test two-staged decoding for " << encodedFilePath << "\n";

    /* Check that decompressed data and the last window match the ground truth. */
    std::ifstream decodedFile( decodedFilePath, std::ios_base::in | std::ios_base::binary );
    std::vector<char> uncompressed( decompressed.size() );
    decodedFile.read( uncompressed.data(), static_cast<std::ptrdiff_t>( uncompressed.size() ) );
    REQUIRE( std::equal( decompressed.begin(), decompressed.end(), uncompressed.begin() ) );

    const auto validWindowSize = std::min( lastWindow.size(), firstBlockSize );
    const auto validWindowMatches = std::equal(
        lastWindow.end() - validWindowSize, lastWindow.end(),
        uncompressed.end() - static_cast<std::ptrdiff_t>( validWindowSize ),
        [] ( auto a, auto b ) { return a == static_cast<decltype( a )>( b ); } );
    REQUIRE( validWindowMatches );
    if ( !validWindowMatches ) {
        for ( size_t i = lastWindow.size() - validWindowSize; i < lastWindow.size(); ++i ) {
            const auto correct = uncompressed[uncompressed.size() - validWindowSize + i];
            const auto decoded = lastWindow.at( i );
            if ( static_cast<char>( decoded ) != correct ) {
                std::cerr << "Decoded contents differ at position " << i << " B: "
                          << decoded << " != " << correct << " ("
                          << (int)decoded << " != " << (int)correct << ") (lastWindow != file)\n";
                break;
            }
        }
    }

    /* Note that CRC32 won't work anyway when there are marker bytes! */
    using DeflateBlock = rapidgzip::deflate::Block</* CRC32 */ false>;

    /* Try reading, starting from second block. */
    gzip::BitReader bitReader{ std::make_unique<StandardFileReader>( encodedFilePath ) };
    bitReader.seek( static_cast<long long int>( secondBlockOffset ) );
    DeflateBlock block;

    {
        const auto error = block.readHeader( bitReader );
        REQUIRE( error == Error::NONE );
    }

    const auto [bufferViews, error] = block.read( bitReader, std::numeric_limits<size_t>::max() );
    REQUIRE( error == Error::NONE );

    deflate::DecodedData decodedData;
    decodedData.append( bufferViews );
    decodedData.replaceMarkers( { lastWindow.data(), lastWindow.size() } );

    std::vector<uint8_t> concatenated;
    for ( auto it = deflate::DecodedData::Iterator( decodedData ); static_cast<bool>( it ); ++it ) {
        const auto [buffer, size] = *it;
        const auto* const ubuffer = reinterpret_cast<const uint8_t*>( buffer );
        concatenated.insert( concatenated.end(), ubuffer, ubuffer + size );
    }

    /* Compare concatenated result. */
    std::vector<uint8_t> decodedBuffer( 1_Mi );
    REQUIRE( decodedBuffer.size() >= concatenated.size() );
    decodedFile.seekg( static_cast<long long int>( firstBlockSize ) );
    decodedFile.read( reinterpret_cast<char*>( decodedBuffer.data() ),
                      static_cast<long long int>( concatenated.size() ) );

    REQUIRE( std::equal( concatenated.begin(), concatenated.end(), decodedBuffer.begin() ) );
    if ( !std::equal( concatenated.begin(), concatenated.end(), decodedBuffer.begin() ) ) {
        for ( size_t i = 0; i < concatenated.size(); ++i ) {
            if ( concatenated[i] != decodedBuffer[i] ) {
                std::cerr << "Decoded contents differ at position " << i << " B: "
                          << concatenated[i] << " != " << decodedBuffer[i] << " ("
                          << (int)concatenated[i] << " != " << (int)decodedBuffer[i] << ") (concatenated != file)\n";
                break;
            }
        }
    }

    /* Replace marker bytes inside the block itself. */
    block.setInitialWindow( { lastWindow.data(), lastWindow.size() } );
}

void
testSeekingWithIndex( const std::filesystem::path& encodedFilePath,
                      const std::filesystem::path& gzipIndexPath,
                      const std::filesystem::path& decodedFilePath )
{
    GzipReader gzipReader{ std::make_unique<StandardFileReader>( encodedFilePath ) };

    /* Remove these tests after adding automatic index creation, i.e., after GzipReader is always seekable. */
    REQUIRE( !gzipReader.seekable() );
    /* Forward seeking may be allowed in the future by simply emulating it with a read, but it would be slow! */
    REQUIRE_THROWS( gzipReader.seek( 10 ) );
    /* Backward seeking should always throw without an index. It should not be implemented in terms of buffers
     * or by reopening the file because it would throw unreliably or simply be slow. */
    REQUIRE_THROWS( gzipReader.seek( 1 ) );

    gzipReader.importIndex( std::make_unique<StandardFileReader>( gzipIndexPath ) );
    REQUIRE( gzipReader.seekable() );

    StandardFileReader decodedFileReader{ decodedFilePath };

    /* Seek forward */
    gzipReader.seek( 128_Ki );
    std::vector<char> decompressed( 1_Mi );
    auto decompressedSize = gzipReader.read( decompressed.data(), decompressed.size() );
    decompressed.resize( decompressedSize );

    decodedFileReader.seek( 128_Ki );
    std::vector<char> decoded( 1_Mi );
    auto decodedSize = decodedFileReader.read( decoded.data(), decoded.size() );
    decoded.resize( decodedSize );
    REQUIRE_EQUAL( decompressed, decoded );

    /* Seek backward */
    gzipReader.seek( 64_Ki );
    decompressed.resize( 1_Mi );
    decompressedSize = gzipReader.read( decompressed.data(), decompressed.size() );
    decompressed.resize( decompressedSize );

    decodedFileReader.seek( 64_Ki );
    decoded.resize( 1_Mi );
    decodedSize = decodedFileReader.read( decoded.data(), decoded.size() );
    decoded.resize( decodedSize );
    REQUIRE_EQUAL( decompressed, decoded );
}

void
testImportIndexRequiresFirstCheckpointAtZero()
{
    const auto appendLittleEndian =
        [] ( std::vector<uint8_t>& data, uint64_t value, size_t size ) {
            for ( size_t i = 0; i < size; ++i ) {
                data.push_back( static_cast<uint8_t>( ( value >> ( 8 * i ) ) & 0xFFU ) );
            }
        };

    /* A valid indexed_gzip header with a single checkpoint that starts at decoded offset 50. The parser bounds
     * the checkpoint but does not require it to start at zero, which the readers do. */
    std::vector<uint8_t> indexData{ 'G', 'Z', 'I', 'D', 'X', 1, 0 };
    appendLittleEndian( indexData, uint64_t( 1000 ), sizeof( uint64_t ) );  // compressed size
    appendLittleEndian( indexData, uint64_t( 100 ), sizeof( uint64_t ) );   // uncompressed size
    appendLittleEndian( indexData, uint64_t( 1 ), sizeof( uint32_t ) );     // checkpoint spacing
    appendLittleEndian( indexData, uint64_t( 32_Ki ), sizeof( uint32_t ) ); // window size
    appendLittleEndian( indexData, uint64_t( 1 ), sizeof( uint32_t ) );     // checkpoint count
    appendLittleEndian( indexData, uint64_t( 1 ), sizeof( uint64_t ) );     // compressed offset
    appendLittleEndian( indexData, uint64_t( 50 ), sizeof( uint64_t ) );    // uncompressed offset
    indexData.push_back( 0 );  // compressed bit offset
    indexData.push_back( 0 );  // no window data

    const std::vector<uint8_t> archive( 1000, 0 );
    GzipReader reader( std::make_unique<BufferViewFileReader>( archive ) );

    bool threwInvalidArgument{ false };
    try {
        reader.importIndex( std::make_unique<BufferViewFileReader>( indexData ) );
    } catch ( const std::invalid_argument& ) {
        threwInvalidArgument = true;
    } catch ( const std::exception& exception ) {
        std::cerr << "Expected std::invalid_argument but caught: " << exception.what() << "\n";
    }
    REQUIRE( threwInvalidArgument );
}


void
testImportIndexRejectsNonIncreasingCompressedOffsets()
{
    const auto appendLittleEndian =
        [] ( std::vector<uint8_t>& data, uint64_t value, size_t size ) {
            for ( size_t i = 0; i < size; ++i ) {
                data.push_back( static_cast<uint8_t>( ( value >> ( 8 * i ) ) & 0xFFU ) );
            }
        };

    const auto makeIndex =
        [&appendLittleEndian] ( uint64_t firstCompressedOffset, uint64_t secondCompressedOffset ) {
            std::vector<uint8_t> data{ 'G', 'Z', 'I', 'D', 'X', 1, 0 };
            appendLittleEndian( data, uint64_t( 1000 ), sizeof( uint64_t ) );  // compressed size
            appendLittleEndian( data, uint64_t( 100 ), sizeof( uint64_t ) );   // uncompressed size
            appendLittleEndian( data, uint64_t( 1 ), sizeof( uint32_t ) );     // checkpoint spacing
            appendLittleEndian( data, uint64_t( 32_Ki ), sizeof( uint32_t ) ); // window size
            appendLittleEndian( data, uint64_t( 2 ), sizeof( uint32_t ) );     // checkpoint count
            appendLittleEndian( data, firstCompressedOffset, sizeof( uint64_t ) );
            appendLittleEndian( data, uint64_t( 0 ), sizeof( uint64_t ) );
            data.push_back( 0 );                                               // compressed bit offset
            data.push_back( 0 );                                               // data flag: no window
            appendLittleEndian( data, secondCompressedOffset, sizeof( uint64_t ) );
            appendLittleEndian( data, uint64_t( 10 ), sizeof( uint64_t ) );
            data.push_back( 0 );
            data.push_back( 0 );
            return data;
        };

    const std::vector<uint8_t> archive( 1000, 0 );
    for ( const auto& [firstOffset, secondOffset] :
          std::vector<std::pair<uint64_t, uint64_t> >{ { 1, 1 }, { 2, 1 } } )
    {
        GzipReader reader( std::make_unique<BufferViewFileReader>( archive ) );
        bool threwInvalidArgument{ false };
        try {
            reader.importIndex( std::make_unique<BufferViewFileReader>( makeIndex( firstOffset, secondOffset ) ) );
        } catch ( const std::invalid_argument& ) {
            threwInvalidArgument = true;
        } catch ( const std::exception& exception ) {
            std::cerr << "Expected std::invalid_argument but caught: " << exception.what() << "\n";
        }
        REQUIRE( threwInvalidArgument );
    }
}


void
testImportIndexRejectsInvalidCompressedSizes( const std::filesystem::path& testsFolder )
{
    const auto appendLittleEndian =
        [] ( std::vector<uint8_t>& data, uint64_t value, size_t size ) {
            for ( size_t i = 0; i < size; ++i ) {
                data.push_back( static_cast<uint8_t>( ( value >> ( 8 * i ) ) & 0xFFU ) );
            }
        };

    /* An indexed_gzip header with a valid first checkpoint but an arbitrary compressed file size. */
    const auto makeIndex =
        [&appendLittleEndian] ( uint64_t compressedSize, uint64_t uncompressedSize = 0 ) {
            std::vector<uint8_t> data{ 'G', 'Z', 'I', 'D', 'X', 1, 0 };
            appendLittleEndian( data, compressedSize, sizeof( uint64_t ) );
            appendLittleEndian( data, uncompressedSize, sizeof( uint64_t ) );
            appendLittleEndian( data, uint64_t( 1 ), sizeof( uint32_t ) );     // checkpoint spacing
            appendLittleEndian( data, uint64_t( 32_Ki ), sizeof( uint32_t ) ); // window size
            appendLittleEndian( data, uint64_t( 1 ), sizeof( uint32_t ) );     // checkpoint count
            appendLittleEndian( data, uint64_t( 0 ), sizeof( uint64_t ) );     // compressed offset
            appendLittleEndian( data, uint64_t( 0 ), sizeof( uint64_t ) );     // uncompressed offset
            data.push_back( 0 );                                               // compressed bit offset
            data.push_back( 0 );                                               // data flag: no window
            return data;
        };

    const std::vector<uint8_t> archive( 1000, 0 );

    /* Positive control: a consistent index must parse and commit, so the rejections below are not merely a
     * malformed-header artifact. */
    {
        GzipReader reader( std::make_unique<UnknownSizeFileReader>( archive ) );
        reader.importIndex( std::make_unique<BufferViewFileReader>( makeIndex( archive.size() ) ),
                            /* parallelization */ 1 );
    }

    /* The index parser compares the stored compressed size against a known archive size and would reject a
     * mismatch itself. Hiding the archive size routes the values to GzipReader::setBlockOffsets. */
    const auto requireInvalidArgument =
        [&] ( uint64_t compressedSize, const std::string& description ) {
            GzipReader reader( std::make_unique<UnknownSizeFileReader>( archive ) );

            bool threwInvalidArgument{ false };
            try {
                reader.importIndex( std::make_unique<BufferViewFileReader>( makeIndex( compressedSize ) ),
                                    /* parallelization */ 1 );
            } catch ( const std::invalid_argument& ) {
                threwInvalidArgument = true;
            } catch ( const std::exception& exception ) {
                std::cerr << description << " threw " << exception.what() << " instead of std::invalid_argument!\n";
            }
            REQUIRE( threwInvalidArgument );
        };

    requireInvalidArgument( std::numeric_limits<uint64_t>::max(), "Unset compressed size" );
    requireInvalidArgument( std::numeric_limits<uint64_t>::max() / 8 + 1,
                            "Compressed size overflowing the bit offset" );

    /* Also test unset uncompressed size and that a rejected import leaves the reader usable. */
    const auto encoded = readFile<std::vector<uint8_t> >( testsFolder / "base64-32KiB.gz" );
    const auto expected = readFile<std::vector<char> >( testsFolder / "base64-32KiB" );

    const auto requireRejectedImportLeavesUsable =
        [&encoded, &expected] ( const std::vector<uint8_t>& indexData ) {
            GzipReader reader( std::make_unique<UnknownSizeFileReader>( encoded ) );
            bool threwInvalidArgument{ false };
            try {
                reader.importIndex( std::make_unique<BufferViewFileReader>( indexData ),
                                    /* parallelization */ 1 );
            } catch ( const std::invalid_argument& ) {
                threwInvalidArgument = true;
            }
            REQUIRE( threwInvalidArgument );

            std::vector<char> decoded;
            std::array<char, 4_Ki> buffer{};
            while ( true ) {
                const auto nBytesRead = reader.read( buffer.data(), buffer.size() );
                if ( nBytesRead == 0 ) {
                    break;
                }
                decoded.insert( decoded.end(), buffer.begin(),
                                buffer.begin() + static_cast<std::ptrdiff_t>( nBytesRead ) );
            }
            REQUIRE_EQUAL( decoded.size(), expected.size() );
            REQUIRE( ( decoded.size() == expected.size() )
                     && std::equal( decoded.begin(), decoded.end(), expected.begin() ) );
        };

    requireRejectedImportLeavesUsable( makeIndex( encoded.size(), std::numeric_limits<uint64_t>::max() ) );
    requireRejectedImportLeavesUsable( makeIndex( 0 ) );
}


void
testSeekingWithBgzfIndex( const std::vector<uint8_t>& compressed,
                          const std::vector<uint8_t>& indexData,
                          const std::vector<char>&    expected )
{
    /* Seeking to a checkpoint inside the first BGZF block must decode the whole block. Without a window in the
     * imported index, the sequential reader falls back to marker mode and drops the decoded data. */
    for ( const auto target : { uintmax_t( 0 ), uintmax_t( 100 ), uintmax_t( 433 ) } ) {
        REQUIRE( static_cast<size_t>( target ) < expected.size() );

        GzipReader reader( std::make_unique<BufferViewFileReader>( compressed ) );
        reader.importIndex( std::make_unique<BufferViewFileReader>( indexData ) );
        REQUIRE( reader.seekable() );

        std::vector<char> decoded;
        try {
            if ( target == 0 ) {
                /* Avoid the early-return path when the position already matches. */
                std::array<char, 1> firstByte{};
                REQUIRE_EQUAL( reader.read( firstByte.data(), firstByte.size() ), size_t( 1 ) );
                REQUIRE_EQUAL( firstByte.front(), expected.front() );
            }

            REQUIRE_EQUAL( reader.seek( static_cast<long long int>( target ) ), target );

            std::array<char, 4_Ki> buffer{};
            while ( true ) {
                const auto nBytesRead = reader.read( buffer.data(), buffer.size() );
                if ( nBytesRead == 0 ) {
                    break;
                }
                decoded.insert( decoded.end(), buffer.begin(),
                                buffer.begin() + static_cast<std::ptrdiff_t>( nBytesRead ) );
            }
        } catch ( const std::exception& exception ) {
            std::cerr << "Seeking to BGZF offset " << target << " threw: " << exception.what() << "\n";
            REQUIRE( false );
            continue;
        }

        const auto expectedSize = expected.size() - static_cast<size_t>( target );
        REQUIRE_EQUAL( decoded.size(), expectedSize );
        REQUIRE( ( decoded.size() == expectedSize )
                 && std::equal( decoded.begin(), decoded.end(),
                                expected.begin() + static_cast<std::ptrdiff_t>( target ) ) );
    }
}


void
testSeekingToEndWithIndex( const std::filesystem::path& encodedFilePath,
                           const std::filesystem::path& gzipIndexPath )
{
    GzipReader reader{ std::make_unique<StandardFileReader>( encodedFilePath ) };
    reader.importIndex( std::make_unique<StandardFileReader>( gzipIndexPath ) );
    REQUIRE( reader.seekable() );

    const auto fileSize = reader.size();
    REQUIRE( fileSize.has_value() );
    const auto compressedEnd = static_cast<size_t>( std::filesystem::file_size( encodedFilePath ) * 8U );

    try {
        REQUIRE_EQUAL( reader.seek( 0, SEEK_END ), *fileSize );
        REQUIRE_EQUAL( reader.tell(), *fileSize );
        REQUIRE( reader.eof() );
        REQUIRE_EQUAL( reader.tellCompressed(), compressedEnd );

        REQUIRE_EQUAL( reader.seek( 0 ), uintmax_t( 0 ) );
        REQUIRE_EQUAL( reader.seek( static_cast<long long int>( *fileSize ) ), *fileSize );
        REQUIRE_EQUAL( reader.tell(), *fileSize );
        REQUIRE( reader.eof() );
        REQUIRE_EQUAL( reader.tellCompressed(), compressedEnd );

        std::array<char, 1> buffer{};
        REQUIRE_EQUAL( reader.read( buffer.data(), buffer.size() ), size_t( 0 ) );
    } catch ( const std::exception& exception ) {
        std::cerr << "Seeking to the indexed file end threw: " << exception.what() << "\n";
        REQUIRE( false );
    }
}


void
testSeekingToStartVerifiesChecksum( const std::filesystem::path& encodedFilePath,
                                    const std::filesystem::path& gzipIndexPath )
{
    auto encoded = readFile<std::vector<uint8_t> >( encodedFilePath );
    const auto indexData = readFile<std::vector<uint8_t> >( gzipIndexPath );
    REQUIRE( encoded.size() > 8 );

    /* Corrupt the first CRC32 byte, which is 8 bytes before the end, without changing the stream structure. */
    encoded[encoded.size() - 8] ^= 0xFF;

    GzipReader reader( std::make_unique<BufferViewFileReader>( encoded ) );
    reader.importIndex( std::make_unique<BufferViewFileReader>( indexData ) );
    REQUIRE( reader.seekable() );

    std::array<char, 1000> prefix{};
    REQUIRE_EQUAL( reader.read( prefix.data(), prefix.size() ), prefix.size() );

    /* Seeking back to the start covers the whole stream again, so the footer checksum must be verified. */
    reader.seek( 0 );

    bool threw{ false };
    std::string message;
    std::array<char, 4_Ki> buffer{};
    try {
        while ( reader.read( buffer.data(), buffer.size() ) > 0 ) {}
    } catch ( const std::exception& exception ) {
        threw = true;
        message = exception.what();
    }
    REQUIRE( threw );
    REQUIRE( message.find( "Mismatching CRC32" ) != std::string::npos );
}


void
testCloningAfterPartialRead( const std::filesystem::path& encodedFilePath,
                             const std::filesystem::path& decodedFilePath )
{
    const auto expected = readFile<std::vector<char> >( decodedFilePath );
    REQUIRE( expected.size() > 128_Ki );

    GzipReader reader( std::make_unique<StandardFileReader>( encodedFilePath ) );

    std::array<char, 1> firstByte{};
    REQUIRE_EQUAL( reader.read( firstByte.data(), firstByte.size() ), size_t( 1 ) );
    REQUIRE_EQUAL( firstByte[0], expected[0] );

    /* The clone must not reference the decoder window of the original reader. */
    const UniqueFileReader clone = reader.clone();

    /* Decode enough data to wrap the original window and overwrite the views held by the clone. */
    std::vector<char> discarded( expected.size() );
    while ( reader.read( discarded.data(), discarded.size() ) > 0 ) {}

    std::vector<char> clonedData( 4_Ki );
    const auto nBytesRead = clone->read( clonedData.data(), clonedData.size() );
    REQUIRE_EQUAL( nBytesRead, clonedData.size() );
    const auto matches = nBytesRead == clonedData.size()
                         && std::equal( clonedData.begin(), clonedData.end(), expected.begin() + 1 );
    REQUIRE( matches );
    if ( !matches ) {
        for ( size_t i = 0; i < clonedData.size(); ++i ) {
            if ( clonedData[i] != expected[i + 1] ) {
                std::cerr << "Cloned reader returned " << static_cast<int>( clonedData[i] )
                          << " instead of " << static_cast<int>( expected[i + 1] )
                          << " at decompressed offset " << ( i + 1 ) << "\n";
                break;
            }
        }
    }
}


void
testSeekingChecksumState( const std::filesystem::path& encodedFilePath,
                          const std::filesystem::path& gzipIndexPath,
                          const std::filesystem::path& decodedFilePath )
{
    const auto expected = readFile<std::vector<char> >( decodedFilePath );
    REQUIRE( expected.size() > 4_Ki );

    GzipReader reader( std::make_unique<StandardFileReader>( encodedFilePath ) );
    reader.importIndex( std::make_unique<StandardFileReader>( gzipIndexPath ) );
    REQUIRE( reader.seekable() );

    /* Read a prefix so that the checksum state only covers part of the stream. */
    std::array<char, 1000> prefix{};
    REQUIRE_EQUAL( reader.read( prefix.data(), prefix.size() ), prefix.size() );
    REQUIRE( std::equal( prefix.begin(), prefix.end(), expected.begin() ) );

    /* Seeking tracks back to the block start and decodes the skipped bytes again. The checksum of that
     * discontinuous range cannot match the footer, so it must not be verified against the footer. */
    reader.seek( 2000 );

    std::vector<char> rest;
    std::array<char, 4_Ki> buffer{};
    while ( true ) {
        const auto nBytesRead = reader.read( buffer.data(), buffer.size() );
        if ( nBytesRead == 0 ) {
            break;
        }
        rest.insert( rest.end(), buffer.begin(), buffer.begin() + nBytesRead );
    }

    REQUIRE_EQUAL( rest.size(), expected.size() - 2000 );
    REQUIRE( ( rest.size() == expected.size() - 2000 )
             && std::equal( rest.begin(), rest.end(), expected.begin() + 2000 ) );
}


void
testCloning( const std::filesystem::path& encodedFilePath )
{
    GzipReader gzipReader{ std::make_unique<StandardFileReader>( encodedFilePath ) };

    std::vector<char> decompressed( 128_Ki );
    auto decompressedSize = gzipReader.read( decompressed.data(), decompressed.size() );
    REQUIRE_EQUAL( decompressedSize, 128_Ki );

    UniqueFileReader clone = gzipReader.clone();
    REQUIRE_EQUAL( gzipReader.tell(), clone->tell() );
    std::vector<char> cloneDecompressed( 128_Ki );
    auto cloneDecompressedSize = clone->read( cloneDecompressed.data(), cloneDecompressed.size() );
    REQUIRE_EQUAL( cloneDecompressedSize, 128_Ki );

    decompressedSize = gzipReader.read( decompressed.data(), decompressed.size() );
    REQUIRE_EQUAL( decompressedSize, 128_Ki );

    REQUIRE_EQUAL( decompressed, cloneDecompressed );
}

[[nodiscard]] std::vector<char>
decodeAllWithGzipReader( const std::vector<uint8_t>& encoded )
{
    GzipReader reader( std::make_unique<BufferViewFileReader>( encoded ) );
    reader.setCRC32Enabled( true );

    std::vector<char> result;
    std::array<char, 4_Ki> buffer{};
    size_t nBytesRead{ 0 };
    do {
        nBytesRead = reader.read( -1, buffer.data(), buffer.size() );
        result.insert( result.end(), buffer.data(), buffer.data() + nBytesRead );
    } while ( nBytesRead > 0 );
    return result;
}


void
testSerialDecoderTrailingZeroPadding( const std::filesystem::path& rootFolder )
{
    const auto encoded = readFile<std::vector<uint8_t> >( rootFolder / "base64-32KiB.gz" );
    const auto expected = readFile<std::vector<char> >( rootFolder / "base64-32KiB" );

    for ( const auto paddingSize : { 1U, 2U, 4U, 8U, 9U, 10U, 1000U } ) {
        auto padded = encoded;
        padded.insert( padded.end(), paddingSize, 0 );
        std::vector<char> decoded;
        try {
            decoded = decodeAllWithGzipReader( padded );
        } catch ( const std::exception& exception ) {
            std::cerr << "Padding size " << paddingSize << " threw: " << exception.what() << "\n";
            REQUIRE( false );
        }
        REQUIRE_EQUAL( decoded.size(), expected.size() );
        REQUIRE( ( decoded.size() == expected.size() )
                 && std::equal( decoded.begin(), decoded.end(), expected.begin() ) );
    }
}


void
testSerialDecoderRawDeflateSevenPaddingBits()
{
    /* Fixed-Huffman block with seven 9-bit literals and the 7-bit EOB: 3 + 7 * 9 + 7 = 73 bits, i.e., the
     * final byte contains exactly one significant bit and seven padding bits. zlib generated this stream with
     * Z_FIXED. Peeking for seven bits used to succeed and the padding was then parsed as another stream. */
    const std::vector<uint8_t> encoded = {
        0x9B, 0x30, 0x71, 0xD2, 0xE4, 0x29, 0x53, 0xA7, 0x01, 0x00
    };
    const std::vector<char> expected = {
        static_cast<char>( 0x90 ), static_cast<char>( 0x91 ), static_cast<char>( 0x92 ),
        static_cast<char>( 0x93 ), static_cast<char>( 0x94 ), static_cast<char>( 0x95 ),
        static_cast<char>( 0x96 )
    };
    const auto decoded = decodeAllWithGzipReader( encoded );
    REQUIRE_EQUAL( decoded.size(), expected.size() );
    REQUIRE( decoded == expected );
}


void
testSerialDecoderRawDeflateFromGzipPayload( const std::filesystem::path& rootFolder )
{
    /* base64-256KiB.gz contains multiple DEFLATE blocks. Strip the gzip header and 8-byte footer to obtain
     * the raw DEFLATE payload, whose final block ends at a bit offset rather than a byte boundary. */
    const auto encoded = readFile<std::vector<uint8_t> >( rootFolder / "base64-256KiB.gz" );
    const auto expected = readFile<std::vector<char> >( rootFolder / "base64-256KiB" );

    gzip::BitReader bitReader( std::make_unique<BufferViewFileReader>( encoded ) );
    const auto headerResult = gzip::readHeader( bitReader );
    REQUIRE_EQUAL( headerResult.second, Error::NONE );
    REQUIRE_EQUAL( bitReader.tell() % BYTE_SIZE, uintmax_t{ 0 } );
    const auto headerSize = static_cast<size_t>( bitReader.tell() / BYTE_SIZE );
    REQUIRE( encoded.size() > headerSize + 8 );

    const std::vector<uint8_t> rawDeflate( encoded.begin() + static_cast<std::ptrdiff_t>( headerSize ),
                                           encoded.end() - 8 );
    const auto decoded = decodeAllWithGzipReader( rawDeflate );
    REQUIRE_EQUAL( decoded.size(), expected.size() );
    REQUIRE( decoded == expected );
}


void
checkLongHeaderField( const std::vector<uint8_t>& header,
                      const size_t                longFieldSize )
{
    {
        gzip::BitReader bitReader( std::make_unique<BufferViewFileReader>( header ) );
        const auto [parsedHeader, error] = gzip::readHeader( bitReader );
        REQUIRE( error == Error::NONE );
        REQUIRE( parsedHeader.comment.has_value() );
        REQUIRE_EQUAL( parsedHeader.comment->size, uint64_t( longFieldSize ) );
        REQUIRE_EQUAL( parsedHeader.comment->data.size(),
                       size_t( gzip::DEFAULT_MAX_CAPTURED_FIELD_SIZE ) );
        REQUIRE_EQUAL( parsedHeader.comment->skippedBytes(),
                       uint64_t( longFieldSize - gzip::DEFAULT_MAX_CAPTURED_FIELD_SIZE ) );
    }

    /* Skipping the field must not reject it and must not copy it. */
    {
        gzip::BitReader bitReader( std::make_unique<BufferViewFileReader>( header ) );
        REQUIRE_EQUAL( gzip::checkHeader( bitReader ), Error::NONE );
    }

    /* The parallel reader passes zero so that the comment is skipped without being copied. */
    {
        gzip::BitReader bitReader( std::make_unique<BufferViewFileReader>( header ) );
        const auto [parsedHeader, error] = gzip::readHeader( bitReader, /* maxCapturedFieldSize */ 0 );
        REQUIRE( error == Error::NONE );
        REQUIRE( parsedHeader.comment.has_value() );
        REQUIRE_EQUAL( parsedHeader.comment->size, uint64_t( longFieldSize ) );
        REQUIRE( parsedHeader.comment->data.empty() );
    }

    /* Detection must recognize the file instead of falling through to "unknown format". */
    {
        const UniqueFileReader reader = std::make_unique<BufferViewFileReader>( header );
        Error gzipHeaderError = Error::NONE;
        const auto detectedFormat = determineFileTypeAndOffset( reader, &gzipHeaderError );
        REQUIRE( detectedFormat.has_value() );
        REQUIRE( detectedFormat->first == FileType::GZIP );
        REQUIRE_EQUAL( gzipHeaderError, Error::NONE );
    }

    /* FEXTRA uses the same capture limit and size accounting. */
    {
        const std::vector<uint8_t> extraHeader = {
            0x1F, 0x8B, 0x08, 0x04, 0, 0, 0, 0, 0, 3,
            4, 0, 1, 2, 3, 4,
        };

        gzip::BitReader bitReader( std::make_unique<BufferViewFileReader>( extraHeader ) );
        const auto [parsedHeader, error] = gzip::readHeader( bitReader, /* maxCapturedFieldSize */ 0 );
        REQUIRE( error == Error::NONE );
        REQUIRE( parsedHeader.extra.has_value() );
        REQUIRE_EQUAL( parsedHeader.extra->size, uint64_t( 4 ) );
        REQUIRE( parsedHeader.extra->data.empty() );
    }

    /* An unterminated field is reported as such, not as an invalid gzip magic. */
    {
        auto unterminated = header;
        unterminated.back() = 'B';
        gzip::BitReader bitReader( std::make_unique<BufferViewFileReader>( unterminated ) );
        const auto [parsedHeader, error] = gzip::readHeader( bitReader );
        REQUIRE( error == Error::EOF_ZERO_STRING );
        REQUIRE( parsedHeader.comment.has_value() );
        REQUIRE_EQUAL( parsedHeader.comment->size, uint64_t( longFieldSize + 1 ) );
        REQUIRE_EQUAL( parsedHeader.comment->data.size(),
                       size_t( gzip::DEFAULT_MAX_CAPTURED_FIELD_SIZE ) );
    }

    /* Detection must preserve the specific gzip header error for the caller. */
    {
        auto unterminated = header;
        unterminated.back() = 'B';
        const UniqueFileReader reader = std::make_unique<BufferViewFileReader>( unterminated );
        Error gzipHeaderError = Error::NONE;
        REQUIRE( !determineFileTypeAndOffset( reader, &gzipHeaderError ).has_value() );
        REQUIRE( gzipHeaderError == Error::EOF_ZERO_STRING );
    }
}


void
testGzipHeaderFieldCapture()
{
    constexpr size_t LONG_FIELD_SIZE = gzip::DEFAULT_MAX_CAPTURED_FIELD_SIZE + 1024 * 1024;

    /* FLG.FCOMMENT with a field longer than the default capture limit. */
    std::vector<uint8_t> header = { 0x1F, 0x8B, 0x08, 0x10, 0, 0, 0, 0, 0, 3 };
    header.insert( header.end(), LONG_FIELD_SIZE, 'A' );
    header.push_back( 0 );

    checkLongHeaderField( header, LONG_FIELD_SIZE );
}


[[nodiscard]] std::vector<uint8_t>
decompressBzip2( const std::filesystem::path& path )
{
    const auto compressed = readFile<std::vector<uint8_t> >( path );
    indexed_bzip2::BZ2Reader reader( std::make_unique<BufferViewFileReader>( compressed ) );

    std::vector<uint8_t> result;
    std::array<char, 4_Ki> buffer{};
    size_t nBytesRead{ 0 };
    do {
        nBytesRead = reader.read( -1, buffer.data(), buffer.size() );
        result.insert( result.end(), buffer.data(), buffer.data() + nBytesRead );
    } while ( nBytesRead > 0 );
    return result;
}


void
testGzipHeaderFieldCaptureFromFile( const std::filesystem::path& rootFolder )
{
    /* The compressed fixture is header-only, like the in-memory header above, so that the final zero byte can
     * still be replaced to test an unterminated field. */
    constexpr size_t LONG_FIELD_SIZE = gzip::DEFAULT_MAX_CAPTURED_FIELD_SIZE + 1024 * 1024;
    const auto header = decompressBzip2( rootFolder / "long-gzip-header-field.gz.bz2" );
    checkLongHeaderField( header, LONG_FIELD_SIZE );
}


void
testZlibHeaderWindowSize()
{
    /* CINFO = 7 means a 32 KiB window. The old calculation shifted 2 instead of 1, wrapping to 0 in uint16_t. */
    const std::vector<uint8_t> zlibHeader = { 0x78, 0x9C };
    gzip::BitReader bitReader( std::make_unique<BufferViewFileReader>( zlibHeader ) );
    const auto [header, error] = zlib::readHeader( bitReader );
    REQUIRE( error == Error::NONE );
    REQUIRE_EQUAL( header.windowSize, uint16_t( 32_Ki ) );
}


void
testSerialDecoderRejectsTruncationAfterHeader( const std::filesystem::path& rootFolder )
{
    const auto encoded = readFile<std::vector<uint8_t> >( rootFolder / "base64-32KiB.gz" );

    /* A gzip member without a name or comment has a 10-byte header. Truncating it directly before the
     * deflate stream must not be reported as a complete empty stream. */
    const std::vector<std::byte> dataToCompress = { std::byte( 'A' ) };
    const auto member = compressWithZlib( dataToCompress, CompressionStrategy::DEFAULT,
                                          /* dictionary */ {}, ContainerFormat::GZIP );

    std::vector<std::vector<uint8_t> > testCases;
    testCases.emplace_back( member.begin(), member.begin() + 10 );
    testCases.emplace_back( member.begin(), member.begin() + static_cast<std::ptrdiff_t>( member.size() / 2 ) );
    testCases.emplace_back( encoded.begin(), encoded.begin() + static_cast<std::ptrdiff_t>( encoded.size() / 2 ) );

    for ( const auto& truncated : testCases ) {
        bool threw{ false };
        try {
            (void)decodeAllWithGzipReader( truncated );
        } catch ( const std::exception& ) {
            threw = true;
        }
        REQUIRE( threw );
    }
}


void
testCheckHeaderReturnsErrorsForTruncatedInput()
{
    /* FNAME is set with a one-byte name, so the header ends at byte 12. */
    const std::vector<uint8_t> header = {
        0x1F, 0x8B, 0x08, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 'a', 0x00,
    };

    for ( size_t size = 0; size <= header.size(); ++size ) {
        const std::vector<uint8_t> truncated( header.begin(), header.begin() + static_cast<std::ptrdiff_t>( size ) );
        gzip::BitReader bitReader( std::make_unique<BufferViewFileReader>( truncated ) );

        std::optional<Error> error;
        try {
            error = gzip::checkHeader( bitReader );
        } catch ( const std::exception& exception ) {
            std::cerr << "checkHeader threw for size " << size << ": " << exception.what() << "\n";
        }
        REQUIRE( error.has_value() );

        if ( size == 0 ) {
            REQUIRE_EQUAL( *error, Error::END_OF_FILE );
        } else if ( size < header.size() ) {
            /* An unterminated FNAME is reported specifically, all other incomplete fixed fields generically. */
            REQUIRE( *error != Error::NONE );
        } else {
            REQUIRE_EQUAL( *error, Error::NONE );
        }
    }

    /* Invalid magic bytes are a returned error as well and were already handled before the EOF fix. */
    const std::vector<uint8_t> invalidMagic = { 0x00, 0x00, 0x00 };
    gzip::BitReader bitReader( std::make_unique<BufferViewFileReader>( invalidMagic ) );
    REQUIRE_EQUAL( gzip::checkHeader( bitReader ), Error::INVALID_GZIP_HEADER );

    /* A declared FEXTRA field that does not fit into the available data is not a complete header. The reader
     * used to clamp the seek to the end of the buffer and report the wrong header end. */
    {
        const std::vector<uint8_t> truncatedExtra = {
            0x1F, 0x8B, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xFF, 0xFF,
        };
        gzip::BitReader extraReader( std::make_unique<BufferViewFileReader>( truncatedExtra ) );
        REQUIRE_EQUAL( gzip::checkHeader( extraReader ), Error::INCOMPLETE_GZIP_HEADER );

        const std::vector<uint8_t> partiallyTruncatedExtra = {
            0x1F, 0x8B, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x04, 0x00, 0x01, 0x02,
        };
        gzip::BitReader partialReader( std::make_unique<BufferViewFileReader>( partiallyTruncatedExtra ) );
        REQUIRE_EQUAL( gzip::checkHeader( partialReader ), Error::INCOMPLETE_GZIP_HEADER );
    }

    /* A complete FEXTRA field is skipped and the reported header end is the real end. */
    {
        const std::vector<uint8_t> extraHeader = {
            0x1F, 0x8B, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x04, 0x00, 0x01, 0x02, 0x03, 0x04,
        };
        gzip::BitReader extraReader( std::make_unique<BufferViewFileReader>( extraHeader ) );
        REQUIRE_EQUAL( gzip::checkHeader( extraReader ), Error::NONE );
        REQUIRE_EQUAL( extraReader.tell(), extraHeader.size() * BYTE_SIZE );
    }
}


void
testFileTypeDetectionWithTruncatedHeader()
{
    /* Two bytes whose first three bits look like a deflate header. Detection must return no type instead of
     * letting EndOfFileReached escape while reading the remaining header bits. */
    const std::vector<uint8_t> data{ 0x00, 0x00 };
    const UniqueFileReader reader = std::make_unique<BufferViewFileReader>( data );
    const auto result = determineFileTypeAndOffset( reader );
    REQUIRE( !result.has_value() );
}


void
testSerialDecoderZlibAdler32( const std::filesystem::path& rootFolder )
{
    const auto encoded = readFile<std::vector<uint8_t> >( rootFolder / "base64-32KiB.zlib" );
    const auto expected = readFile<std::vector<char> >( rootFolder / "base64-32KiB" );

    const auto decodeAll =
        [] ( const std::vector<uint8_t>& data )
        {
            GzipReader reader( std::make_unique<BufferViewFileReader>( data ) );
            reader.setCRC32Enabled( true );

            std::vector<char> result;
            std::array<char, 4_Ki> buffer{};
            size_t nBytesRead{ 0 };
            do {
                nBytesRead = reader.read( -1, buffer.data(), buffer.size() );
                result.insert( result.end(), buffer.data(), buffer.data() + nBytesRead );
            } while ( nBytesRead > 0 );
            return result;
        };

    const auto decoded = decodeAll( encoded );
    REQUIRE_EQUAL( decoded.size(), expected.size() );
    REQUIRE( ( decoded.size() == expected.size() )
             && std::equal( decoded.begin(), decoded.end(), expected.begin() ) );

    /* The last four bytes contain the big-endian Adler-32 of the decompressed data. */
    auto corruptedAdler = encoded;
    corruptedAdler.back() ^= 0xFF;

    bool threw{ false };
    std::string message;
    try {
        (void)decodeAll( corruptedAdler );
    } catch ( const std::exception& exception ) {
        threw = true;
        message = exception.what();
    }
    REQUIRE( threw );
    REQUIRE( message.find( "Mismatching Adler32" ) != std::string::npos );
}


int
main( int    argc,
      char** argv )
{
    if ( argc == 0 ) {
        std::cerr << "Expected at least the launch command as the first argument!\n";
        return 1;
    }

    testSerialDecoderNanoSampleStoppingPoints();
    testSerialDecoderNanoSample();
    for ( const auto multiples : { 1, 2, 3, 10 } ) {
        for ( const auto bufferSize : std::vector<size_t>{ 1, 2, 3, 4, 12, 32, 300, 1_Ki, 1_Mi } ) {
            std::cerr << "Try to decode " << multiples << " nano samples with buffer size: " << bufferSize << "\n";
            testSerialDecoderNanoSample( multiples, bufferSize );
        }
    }

    const std::string binaryFilePath( argv[0] );
    std::string binaryFolder = ".";
    if ( const auto lastSlash = binaryFilePath.find_last_of( '/' ); lastSlash != std::string::npos ) {
        binaryFolder = std::string( binaryFilePath.begin(),
                                    binaryFilePath.begin() + static_cast<std::string::difference_type>( lastSlash ) );
    }
    const auto testsFolder =
        static_cast<std::filesystem::path>(
            findParentFolderContaining( binaryFolder, "src/tests/data/base64-256KiB.bgz" )
        ) / "src" / "tests" / "data";

    testGzipHeaderFieldCapture();
    testGzipHeaderFieldCaptureFromFile( testsFolder );
    testSerialDecoderRawDeflateSevenPaddingBits();
    testSerialDecoderRawDeflateFromGzipPayload( testsFolder );
    testZlibHeaderWindowSize();
    testSerialDecoderZlibAdler32( testsFolder );
    testSerialDecoderTrailingZeroPadding( testsFolder );
    testSerialDecoderRejectsTruncationAfterHeader( testsFolder );
    testCloningAfterPartialRead( testsFolder / "base64-256KiB.gz", testsFolder / "base64-256KiB" );
    testSeekingChecksumState( testsFolder / "base64-256KiB.gz",
                              testsFolder / "base64-256KiB.gz.index",
                              testsFolder / "base64-256KiB" );
    testSeekingToStartVerifiesChecksum( testsFolder / "base64-256KiB.gz",
                                        testsFolder / "base64-256KiB.gz.index" );
    testImportIndexRequiresFirstCheckpointAtZero();
    testImportIndexRejectsNonIncreasingCompressedOffsets();
    testImportIndexRejectsInvalidCompressedSizes( testsFolder );
    testSeekingWithBgzfIndex(
        readFile<std::vector<uint8_t> >( testsFolder / "base64-256KiB.bgz" ),
        readFile<std::vector<uint8_t> >( testsFolder / "base64-256KiB.bgz.gzi" ),
        readFile<std::vector<char> >( testsFolder / "base64-256KiB" ) );

    /* A first BGZF member smaller than 32 KiB never leaves marker mode, which makes the dropped output visible.
     * Duplicate one member so that the .gzi has one record for the second member and is not mistaken for a
     * gztool index whose magic bytes are eight zero bytes. */
    {
        const auto singleMember = readFile<std::vector<uint8_t> >( testsFolder / "dolorem-ipsum.txt.bgz" );
        REQUIRE_EQUAL( singleMember.size(), size_t( 497 ) );
        const std::vector<uint8_t> member( singleMember.begin(), singleMember.begin() + 469 );
        std::vector<uint8_t> compressed;
        compressed.insert( compressed.end(), member.begin(), member.end() );
        compressed.insert( compressed.end(), member.begin(), member.end() );
        compressed.insert( compressed.end(), singleMember.end() - 28, singleMember.end() );

        const auto decodedSingle = readFile<std::vector<char> >( testsFolder / "dolorem-ipsum.txt" );
        std::vector<char> expected( decodedSingle );
        expected.insert( expected.end(), decodedSingle.begin(), decodedSingle.end() );

        std::vector<uint8_t> indexData;
        const auto appendLittleEndian =
            [&indexData] ( uint64_t value ) {
                for ( size_t i = 0; i < sizeof( value ); ++i ) {
                    indexData.push_back( static_cast<uint8_t>( ( value >> ( 8 * i ) ) & 0xFFU ) );
                }
            };
        appendLittleEndian( 1 );            /* one record for the second member */
        appendLittleEndian( 469 );          /* compressed offset */
        appendLittleEndian( decodedSingle.size() );  /* uncompressed offset */

        testSeekingWithBgzfIndex( compressed, indexData, expected );
    }

    testSeekingToEndWithIndex( testsFolder / "base64-256KiB.gz",
                               testsFolder / "base64-256KiB.gz.index" );
    for ( auto const& entry : std::filesystem::directory_iterator( testsFolder ) ) {
        if ( !entry.is_regular_file() || !entry.path().has_extension() ) {
            continue;
        }

        const auto extension = entry.path().extension().string();
        const std::unordered_set<std::string> validExtensions = {
            ".deflate", ".gz", ".bgz", ".igz", ".migz", ".pgzf", ".pigz", ".zlib",
        };
        if ( validExtensions.find( extension ) == validExtensions.end() ) {
            continue;
        }

        const auto& encodedFilePath = entry.path();
        auto decodedFilePath = entry.path();
        decodedFilePath.replace_extension( "" );
        if ( !std::filesystem::exists( decodedFilePath ) ) {
            continue;
        }

        for ( const auto bufferSize : std::vector<size_t>{ 1, 2, 12, 32, 1000, 1_Ki, 128_Ki, 1_Mi, 64_Mi } ) {
            try {
                testSerialDecoder( decodedFilePath, encodedFilePath, bufferSize );
            } catch ( const std::exception& e ) {
                std::cerr << "Exception was thrown: " << e.what() << "\n";
                REQUIRE( false );
            }
        }

        testTwoStagedDecoding( encodedFilePath.string(), decodedFilePath.string() );

        const auto gzipIndexPath = entry.path().string() + ".index";
        if ( !std::filesystem::exists( gzipIndexPath ) ) {
            continue;
        }

        testSeekingWithIndex( encodedFilePath, gzipIndexPath, decodedFilePath );
        testCloning( encodedFilePath );
    }

    testCheckHeaderReturnsErrorsForTruncatedInput();
    testFileTypeDetectionWithTruncatedHeader();

    std::cout << "Tests successful: " << ( gnTests - gnTestErrors ) << " / " << gnTests << "\n";

    return gnTestErrors == 0 ? 0 : 1;
}
