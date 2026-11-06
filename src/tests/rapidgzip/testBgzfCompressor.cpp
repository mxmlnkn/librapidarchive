#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <numeric>
#include <vector>

#include <core/DataGenerators.hpp>
#include <core/TestHelpers.hpp>
#include <filereader/BufferView.hpp>
#include <rapidgzip/gzip/BgzfCompressor.hpp>
#include <rapidgzip/gzip/GzipReader.hpp>


namespace rapidgzip
{
[[nodiscard]] std::vector<uint8_t>
decode( const std::vector<uint8_t>& compressed )
{
    auto reader = GzipReader( std::make_unique<BufferViewFileReader>( compressed ) );
    reader.setCRC32Enabled( true );

    std::vector<uint8_t> result;
    std::array<char, 8_Ki> buffer{};
    while ( true ) {
        const auto nBytesRead = reader.read( buffer.data(), buffer.size() );
        if ( nBytesRead == 0 ) {
            break;
        }
        const auto* const bytes = reinterpret_cast<const uint8_t*>( buffer.data() );
        result.insert( result.end(), bytes, bytes + nBytesRead );
    }
    return result;
}


void
testBlockStructure( const std::vector<uint8_t>&    input,
                    const size_t                   blockSize,
                    const int                      compressionLevel,
                    const BGZF::CompressionBackend backend )
{
    REQUIRE( blockSize > 0 );

    std::vector<uint8_t> stream;
    size_t inputOffset{ 0 };
    while ( inputOffset < input.size() ) {
        const auto chunkSize = std::min( blockSize, input.size() - inputOffset );
        const auto blocks = BGZF::compressBlocks( input.data() + inputOffset, chunkSize, compressionLevel, backend );
        REQUIRE( !blocks.empty() );

        size_t chunkOffset{ 0 };
        for ( const auto& block : blocks ) {
            REQUIRE( block.data.size() >= 26 );
            REQUIRE( block.data.size() <= BGZF::MAX_BLOCK_SIZE );
            REQUIRE( block.data[0] == 0x1F );
            REQUIRE( block.data[1] == 0x8B );
            REQUIRE( block.data[2] == 0x08 );
            REQUIRE( block.data[3] == 0x04 );
            REQUIRE( block.data[12] == 'B' );
            REQUIRE( block.data[13] == 'C' );
            REQUIRE( block.data[14] == 0x02 );
            REQUIRE( block.data[15] == 0x00 );

            const auto bsize = static_cast<size_t>( block.data[16] )
                               | ( static_cast<size_t>( block.data[17] ) << 8U );
            REQUIRE_EQUAL( bsize + 1U, block.data.size() );

            const auto footer = block.data.data() + block.data.size() - 8;
            const auto isize = static_cast<uint32_t>( footer[4] )
                               | ( static_cast<uint32_t>( footer[5] ) << 8U )
                               | ( static_cast<uint32_t>( footer[6] ) << 16U )
                               | ( static_cast<uint32_t>( footer[7] ) << 24U );
            REQUIRE_EQUAL( isize, block.uncompressedSize );
            REQUIRE( block.uncompressedSize <= chunkSize );

            const auto expected = std::vector<uint8_t>(
                input.begin() + inputOffset + chunkOffset,
                input.begin() + inputOffset + chunkOffset + block.uncompressedSize );
            REQUIRE( decode( block.data ) == expected );
            chunkOffset += block.uncompressedSize;

            stream.insert( stream.end(), block.data.begin(), block.data.end() );
        }
        REQUIRE_EQUAL( chunkOffset, chunkSize );
        inputOffset += chunkSize;
    }
    REQUIRE_EQUAL( inputOffset, input.size() );
    REQUIRE( decode( stream ) == input );

    stream.insert( stream.end(), BGZF::END_OF_FILE_BLOCK.begin(), BGZF::END_OF_FILE_BLOCK.end() );
    REQUIRE( decode( stream ) == input );
}


void
testEmptyInput()
{
    const auto blocks = BGZF::compressBlocks( nullptr, 0, 6 );
    REQUIRE( blocks.empty() );

    REQUIRE_EQUAL( BGZF::END_OF_FILE_BLOCK.size(), 28U );
    REQUIRE( decode( std::vector<uint8_t>( BGZF::END_OF_FILE_BLOCK.begin(), BGZF::END_OF_FILE_BLOCK.end() ) ).empty() );
}
}  // namespace rapidgzip


int
main()
{
    using namespace rapidgzip;

    const auto text = std::vector<uint8_t>( 100'000, static_cast<uint8_t>( 'A' ) );
    std::vector<uint8_t> random( 200'000 );
    fillWithRandomData( random.data(), random.size() );

    for ( const auto level : { 0, 6 } ) {
        for ( const auto blockSize : { size_t( 1_Ki ), size_t( 32_Ki ), size_t( 64_Ki ) } ) {
            testBlockStructure( text, blockSize, level, BGZF::CompressionBackend::ZLIB );
            testBlockStructure( random, blockSize, level, BGZF::CompressionBackend::ZLIB );
        }
    }

#ifdef LIBRAPIDARCHIVE_WITH_ISAL
    for ( const auto level : { 1, 3 } ) {
        for ( const auto blockSize : { size_t( 1_Ki ), size_t( 64_Ki ) } ) {
            testBlockStructure( text, blockSize, level, BGZF::CompressionBackend::ISAL );
            testBlockStructure( random, blockSize, level, BGZF::CompressionBackend::ISAL );
        }
    }
#endif

    /* Incompressible 64 KiB inputs must be split because the BGZF BSIZE field is only 16-bit. */
    std::vector<uint8_t>random64K( 64_Ki );
    fillWithRandomData( random64K.data(), random64K.size() );
    const auto blocks = BGZF::compressBlocks( random64K.data(), random64K.size(), 6 );
    REQUIRE( blocks.size() >= 2 );
    for ( const auto& block : blocks ) {
        REQUIRE( block.data.size() <= BGZF::MAX_BLOCK_SIZE );
    }

    testEmptyInput();

    std::cout << "Tests successful: " << gnTests << " / " << ( gnTests + gnTestErrors ) << "\n";
    return gnTestErrors == 0 ? 0 : 1;
}
