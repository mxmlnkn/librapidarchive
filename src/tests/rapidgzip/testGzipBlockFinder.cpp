#include <array>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <core/BitManipulation.hpp>
#include <core/common.hpp>
#include <core/FileUtils.hpp>
#include <core/TestHelpers.hpp>
#include <filereader/BufferView.hpp>
#include <filereader/Standard.hpp>
#include <rapidgzip/blockfinder/DynamicHuffman.hpp>
#include <rapidgzip/blockfinder/PigzStringView.hpp>
#include <rapidgzip/blockfinder/Uncompressed.hpp>
#include <rapidgzip/AdaptiveChunkSchedule.hpp>
#include <rapidgzip/GzipBlockFinder.hpp>
#include <rapidgzip/PartitionGuessSchedule.hpp>


using namespace rapidgzip;


namespace
{
void
testBgzfBlockFinderWithUnknownFileSize( const std::filesystem::path& path )
{
    const auto data = readFile<std::vector<uint8_t> >( path );
    REQUIRE( data.size() > 18 );

    GzipBlockFinder blockFinder( std::make_unique<UnknownSizeFileReader>( data ), /* spacing */ 4_Mi );
    REQUIRE( blockFinder.get( 0, 0 ).first == std::optional<size_t>( 18U * CHAR_BIT ) );

    /* Before the fix, requesting an index beyond the last found block made the Bgzf finder return its
     * end-of-file sentinel, which was stored as a block offset and then returned forever. */
    for ( size_t blockIndex = 1; blockIndex < 8; ++blockIndex ) {
        const auto [offset, returnCode] = blockFinder.get( blockIndex, 0 );
        REQUIRE( !offset );
        REQUIRE( returnCode == BlockFinderInterface::GetReturnCode::FAILURE );
    }

    /* Offsets between confirmed blocks resolve to the containing block. */
    blockFinder.setBlockOffsets( { 18U * CHAR_BIT, 1000U * CHAR_BIT } );
    REQUIRE_EQUAL( blockFinder.find( 18U * CHAR_BIT ), 0U );
    REQUIRE_EQUAL( blockFinder.find( 19U * CHAR_BIT ), 0U );
    REQUIRE_EQUAL( blockFinder.find( 999U * CHAR_BIT ), 0U );
    REQUIRE_EQUAL( blockFinder.find( 1000U * CHAR_BIT ), 1U );
}
}  // namespace


/** Requires at least 13 valid bits inside the lowest bits of @ref bits! */
[[nodiscard]] bool
isValidDynamicHuffmanBlock( uint32_t bits )
{
    using namespace rapidgzip::deflate;

    const auto finalBlock = bits & nLowestBitsSet<uint32_t, 1U>();
    if ( finalBlock == 0b1 ) {
        return false;
    }
    bits >>= 1U;

    const auto compressionType = bits & nLowestBitsSet<uint32_t, 2U>();
    if ( compressionType != 0b10 ) {
        return false;
    }
    bits >>= 2U;

    const auto codeCount = bits & nLowestBitsSet<uint32_t, 5U>();
    if ( 257U + codeCount > MAX_LITERAL_OR_LENGTH_SYMBOLS ) {
        return false;
    }
    bits >>= 5U;

    const auto distanceCodeCount = bits & nLowestBitsSet<uint32_t, 5U>();
    return 1U + distanceCodeCount <= MAX_DISTANCE_SYMBOL_COUNT;
}


void
testDynamicHuffmanBlockFinder()
{
    using namespace rapidgzip::blockfinder;

    /* Note that it non-final dynamic blocks must begin with 0b100 (bits are read from lowest to highest bit).
     * From that we can already construct some tests. */
    REQUIRE( nextDeflateCandidate<0>( 0b0 ) == 0 );
    REQUIRE( nextDeflateCandidate<1>( 0b1 ) == 1 );
    REQUIRE( nextDeflateCandidate<1>( 0b0 ) == 0 );

    REQUIRE( nextDeflateCandidate<2>( 0b01 ) == 1 );
    REQUIRE( nextDeflateCandidate<2>( 0b00 ) == 0 );
    REQUIRE( nextDeflateCandidate<2>( 0b11 ) == 2 );
    REQUIRE( nextDeflateCandidate<2>( 0b10 ) == 2 );

    REQUIRE( nextDeflateCandidate<3>( 0b001 ) == 1 );
    REQUIRE( nextDeflateCandidate<3>( 0b000 ) == 1 );
    REQUIRE( nextDeflateCandidate<3>( 0b011 ) == 2 );
    REQUIRE( nextDeflateCandidate<3>( 0b010 ) == 2 );
    REQUIRE( nextDeflateCandidate<3>( 0b101 ) == 3 );
    REQUIRE( nextDeflateCandidate<3>( 0b100 ) == 0 );
    REQUIRE( nextDeflateCandidate<3>( 0b111 ) == 3 );
    REQUIRE( nextDeflateCandidate<3>( 0b110 ) == 3 );

    REQUIRE( nextDeflateCandidate< 8>( 0x7CU ) == 0 );
    REQUIRE( nextDeflateCandidate<10>( 0x7CU ) == 0 );
    REQUIRE( nextDeflateCandidate<14>( 0x7CU ) == 0 );

    const auto& LUT = NEXT_DYNAMIC_DEFLATE_CANDIDATE_LUT<OPTIMAL_NEXT_DEFLATE_LUT_SIZE>;
    for ( uint32_t bits = 0; bits < LUT.size(); ++bits ) {
        REQUIRE( isValidDynamicHuffmanBlock( bits ) == ( LUT[bits] <= 0 ) );
        if ( isValidDynamicHuffmanBlock( bits ) != ( LUT[bits] <= 0 ) ) {
            std::cerr << "Results differ for bits: 0x" << std::hex << bits << std::dec
                      << ", isValidDynamicHuffmanBlock: " << ( isValidDynamicHuffmanBlock( bits ) ? "true" : "false" )
                      << "\n";
        }
    }
}


void
testPigzStringViewShortBoundary()
{
    /* Valid gzip header whose bytes 3..6 are 00 00 FF FF, i.e., the empty deflate block pattern starts at 3.
     * Using a small analysis read size forces the pattern to be found across a buffer boundary without
     * requiring a custom FileReader. */
    std::vector<uint8_t> data{ 0x1F, 0x8B, 0x08, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0xFF };
    data.resize( 64, 0 );

    blockfinder::PigzStringView blockFinder(
        std::make_unique<BufferViewFileReader>( data ), /* readSize */ 3U );

    const auto firstBlockOffset = blockFinder.find();
    REQUIRE( firstBlockOffset.has_value() );
    REQUIRE_EQUAL( *firstBlockOffset, 10U * CHAR_BIT );  // First deflate block after the gzip header.

    /* The pattern is at byte offset 4, so it is only visible after the boundary view includes bytes 3..7. */
    const auto blockOffset = blockFinder.find();
    REQUIRE( blockOffset.has_value() );
    REQUIRE_EQUAL( *blockOffset, 8U * CHAR_BIT );
    REQUIRE( !blockFinder.find() );
}


void
testUncompressedBlockFinderAtStart()
{
    /* A stored-block-like pattern at the very first byte used to underflow offset - MAX_PRECEDING_BITS
     * and throw instead of reporting that no following block was found. */
    const std::vector<uint8_t> data{ 0x01, 0x04, 0x00, 0xFB, 0xFF, 'a', 'b', 'c', 'd' };
    gzip::BitReader bitReader( std::make_unique<BufferViewFileReader>( data ) );
    const auto result = blockfinder::seekToNonFinalUncompressedDeflateBlock( bitReader );
    REQUIRE_EQUAL( result.first, std::numeric_limits<uint64_t>::max() );
    REQUIRE_EQUAL( result.second, std::numeric_limits<uint64_t>::max() );
}


void
testUncompressedBlockFinder( const std::filesystem::path&                       path,
                             const std::vector<std::pair<uint64_t, uint64_t> >& expected )
{
    gzip::BitReader bitReader( std::make_unique<StandardFileReader>( path.string() ) );

    std::vector<std::pair<uint64_t, uint64_t> > foundRanges;
    while ( true ) {
        const auto foundRange = blockfinder::seekToNonFinalUncompressedDeflateBlock( bitReader );
        if ( foundRange.first == std::numeric_limits<uint64_t>::max() ) {
            break;
        }

        /* Test that we do not enter an infinite loop. */
        if ( !foundRanges.empty() && ( foundRanges.back() == foundRange ) ) {
            REQUIRE( foundRanges.back() != foundRange );
            break;
        }

        foundRanges.emplace_back( foundRange );
        bitReader.seek( static_cast<long long int>( foundRange.second ) + 1 );
    }

    const auto printRanges =
        [&bitReader] ( const auto& offsetRanges ) {
            std::stringstream message;
            for ( const auto& [start, stop] : offsetRanges ) {
                bitReader.seek( stop + 3 );
                message << std::dec << "    [" << start << ", " << stop << "] -> size: 0x"
                        << std::hex << bitReader.peek<32>() << "\n";
            }
            return std::move( message ).str();
        };

    REQUIRE_EQUAL( foundRanges.size(), expected.size() );
    REQUIRE( foundRanges == expected );
    if ( foundRanges != expected ) {
        std::cerr << "Found ranges:\n" << printRanges( foundRanges );
        std::cerr << "Expected ranges:\n" << printRanges( expected );
    }

    /* Search in 1 B blocks. */
    foundRanges.clear();
    static constexpr auto BLOCK_SIZE = 8U;  /** in bits */
    for ( size_t offset = 0; offset < bitReader.size().value(); offset += BLOCK_SIZE ) {
        bitReader.seek( static_cast<long long int>( offset ) );
        const auto foundRange = blockfinder::seekToNonFinalUncompressedDeflateBlock( bitReader, offset + BLOCK_SIZE );
        if ( foundRange.first != std::numeric_limits<uint64_t>::max() ) {
            const auto validResult = rangesIntersect( foundRange, std::make_pair( offset, offset + BLOCK_SIZE ) );
            REQUIRE( validResult );
            if ( !validResult ) {
                std::cerr << "Found range: [" << formatBits( foundRange.first ) << ", "
                          << formatBits( foundRange.second ) << "] is outside of search range ["
                          << formatBits( offset ) << ", " << formatBits( offset + BLOCK_SIZE ) << "]\n";
            }
            foundRanges.emplace_back( foundRange );
        }
    }

    /* It is valid for there to be duplicates because the allowed start range may be 3 to 10 bits before the
     * uncompressed block size depending on how many zero bits there are. */
    foundRanges.erase( std::unique( foundRanges.begin(), foundRanges.end() ), foundRanges.end() );

    REQUIRE_EQUAL( foundRanges.size(), expected.size() );
    REQUIRE( foundRanges == expected );
    if ( foundRanges != expected ) {
        std::cerr << "Found ranges:\n" << printRanges( foundRanges );
        std::cerr << "Expected ranges:\n" << printRanges( expected );
    }
}


void
testFixedSpacingGuessSchedule()
{
    rapidgzip::PartitionGuessSchedule schedule;
    const auto spacing = 512_Ki * BYTE_SIZE;

    REQUIRE( schedule.get( 0, 0, std::nullopt, spacing ) == std::optional<uint64_t>( 512_Ki * BYTE_SIZE ) );
    REQUIRE( schedule.get( 1, 0, std::nullopt, spacing ) == std::optional<uint64_t>( 1024_Ki * BYTE_SIZE ) );
    REQUIRE( schedule.get( 0, 300_Ki * BYTE_SIZE, std::nullopt, spacing )
             == std::optional<uint64_t>( 512_Ki * BYTE_SIZE ) );

    REQUIRE( schedule.find( 512_Ki * BYTE_SIZE, 0, spacing ) == std::optional<size_t>( 0U ) );
    REQUIRE( !schedule.find( 300_Ki * BYTE_SIZE, 0, spacing ).has_value() );
    REQUIRE( !schedule.find( 0, 0, spacing ).has_value() );

    REQUIRE_EQUAL( schedule.partitionContaining( 600_Ki * BYTE_SIZE, spacing ), 512_Ki * BYTE_SIZE );
    REQUIRE( !schedule.get( 0, 0, 512_Ki * BYTE_SIZE, spacing ).has_value() );
}


void
testAdaptiveChunkSchedule()
{
    using rapidgzip::AdaptiveChunkSchedule;

    const auto spacing = 512_Ki * BYTE_SIZE;

    /* With a fixed spacing this is a pure fixed-spacing grid. Confirmed offsets only determine which
     * emitted guesses are still speculative. Emitted guesses stay as stable cache keys. */
    {
        AdaptiveChunkSchedule schedule( spacing );
        REQUIRE( schedule.get( 0, 0, std::nullopt ) == std::optional<uint64_t>( spacing ) );
        REQUIRE( schedule.get( 1, 0, std::nullopt ) == std::optional<uint64_t>( 2U * spacing ) );
        REQUIRE( schedule.get( 2, 0, std::nullopt ) == std::optional<uint64_t>( 3U * spacing ) );

        REQUIRE( schedule.get( 0, 600_Ki * BYTE_SIZE, std::nullopt )
                 == std::optional<uint64_t>( 2U * spacing ) );
        REQUIRE_EQUAL( schedule.partitionContaining( 600_Ki * BYTE_SIZE ), spacing );
        REQUIRE( schedule.find( 3U * spacing, 600_Ki * BYTE_SIZE ) == std::optional<size_t>( 1U ) );
        REQUIRE( schedule.find( 2U * spacing, 600_Ki * BYTE_SIZE ) == std::optional<size_t>( 0U ) );
        REQUIRE( !schedule.find( 300_Ki * BYTE_SIZE, 0 ).has_value() );
    }

    /* Out of range guesses are not emitted. */
    {
        AdaptiveChunkSchedule schedule( spacing );
        REQUIRE( !schedule.get( 0, 0, spacing ).has_value() );
    }

    /* Changing the spacing only affects guesses that have not been emitted yet. New guesses start from the
     * last emitted guess. */
    {
        AdaptiveChunkSchedule schedule( spacing );
        REQUIRE( schedule.get( 0, 0, std::nullopt ) == std::optional<uint64_t>( spacing ) );
        REQUIRE( schedule.get( 1, 0, std::nullopt ) == std::optional<uint64_t>( 2U * spacing ) );

        schedule.setSpacingInBits( 256_Ki * BYTE_SIZE );
        REQUIRE( schedule.get( 2, 0, std::nullopt ) == std::optional<uint64_t>( 1280_Ki * BYTE_SIZE ) );
        REQUIRE( schedule.get( 3, 0, std::nullopt ) == std::optional<uint64_t>( 3U * spacing ) );

        REQUIRE_EQUAL( schedule.partitionContaining( 600_Ki * BYTE_SIZE ), spacing );
        REQUIRE_EQUAL( schedule.partitionContaining( 1300_Ki * BYTE_SIZE ), ( 2U * 512_Ki + 256_Ki ) * BYTE_SIZE );
    }

    /* A guess that is confirmed exactly is not treated as unconfirmed. */
    {
        AdaptiveChunkSchedule schedule( spacing );
        REQUIRE( schedule.get( 1, 0, std::nullopt ) == std::optional<uint64_t>( 2U * spacing ) );
        REQUIRE( schedule.get( 0, 2U * spacing, std::nullopt )
                 == std::optional<uint64_t>( 3U * spacing ) );
    }
}


void
testAdaptiveChunkScheduleUpdate()
{
    using rapidgzip::BlockMap;

    const auto spacing = 512_Ki * BYTE_SIZE;
    const auto spacingInBits = spacing;

    /* The just-confirmed block is already included via its stored size. */
    {
        BlockMap blockMap;
        AdaptiveChunkSchedule schedule( spacingInBits );

        blockMap.push( 0, 1000, 2000 );

        REQUIRE( schedule.update( blockMap, 8_Mi ) );
        REQUIRE_EQUAL( schedule.currentSpacingInBits(), 256_Ki * BYTE_SIZE );
    }

    /* A low-ratio window grows the spacing back after a high-ratio shrink. */
    {
        BlockMap blockMap;
        AdaptiveChunkSchedule schedule( 4_Mi * BYTE_SIZE );

        /* Shrink to the floor with a high-ratio window. */
        blockMap.push( 0, 1_Mi, 10_Mi );
        REQUIRE( schedule.update( blockMap, 100 ) );
        REQUIRE_EQUAL( schedule.currentSpacingInBits(), 256_Ki * BYTE_SIZE );

        /* Two newer ratio-2 blocks fill a 4 MiB window that excludes the older high-ratio block. */
        blockMap.push( 1_Mi, 8_Mi, 2_Mi );
        blockMap.push( 9_Mi, 8_Mi, 2_Mi );
        REQUIRE( schedule.update( blockMap, 4_Mi ) );
        REQUIRE_EQUAL( schedule.currentSpacingInBits(), 1_Mi * BYTE_SIZE );
    }

    /* The window excludes the older high-ratio block: ratio 16 instead of ~27 halves 4 MiB twice. */
    {
        BlockMap blockMap;
        AdaptiveChunkSchedule schedule( 4_Mi * BYTE_SIZE );

        blockMap.push( 0, 5_Mi, 50_Mi );    /* old high-ratio block */
        blockMap.push( 5_Mi, 8_Mi, 16_Mi );
        blockMap.push( 13_Mi, 8_Mi, 16_Mi );
        blockMap.push( 21_Mi, 8_Mi, 16_Mi );

        REQUIRE( schedule.update( blockMap, 48_Mi ) );
        REQUIRE_EQUAL( schedule.currentSpacingInBits(), 1_Mi * BYTE_SIZE );
    }

    /* Without a decoded-size limit there is nothing to optimize. */
    {
        BlockMap blockMap;
        AdaptiveChunkSchedule schedule( spacingInBits );
        blockMap.push( 0, 1000, 2000 );
        blockMap.push( 1000, 1000, 2000 );
        REQUIRE( !schedule.update( blockMap, std::numeric_limits<uint64_t>::max() ) );
        REQUIRE_EQUAL( schedule.currentSpacingInBits(), spacingInBits );
    }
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
    const auto testsFolder =
        static_cast<std::filesystem::path>(
            findParentFolderContaining( binaryFolder, "src/tests/data/random-128KiB.bgz" )
        ) / "src" / "tests" / "data";

    /* Note that rapidgzip --analyze shows the real offset to be 199507 but depending on the preceding bits
     * the range can go all the way back to the last byte boundary. In this case it goes back 1 bit. */
    testUncompressedBlockFinder( testsFolder / "base64-64KiB.pigz", { { 199506, 199509 } } );

    /* Note that rapidgzip --analyze shows the real offset to be 24942 * BYTE_SIZE + 7 but depending on the preceding bits
     * the range can go all the way back to the last byte boundary. In this case it goes back 1 bit. */
    testUncompressedBlockFinder( testsFolder / "base64-64KiB-7b-offset-uncompressed.pigz",
                                 { { 24942 * BYTE_SIZE + 6, 24944 * BYTE_SIZE - 3 } } );

    /* Because the whole file consists of compressed blocks, the +5 can be easily explained.
     * After a compressed block, the next one will begin at byte-boundary but the latest it might begin is at
     * the next byte boundary minus 3 0-bits (non-final block + block type 0b00). */
    const std::vector<std::pair<uint64_t, uint64_t> > expectedOffsetRanges = {
        { 24ULL    * BYTE_SIZE - 2ULL, 24ULL    * BYTE_SIZE + 5ULL },
        { 32806ULL * BYTE_SIZE       , 32806ULL * BYTE_SIZE + 5ULL },
        { 65604ULL * BYTE_SIZE       , 65604ULL * BYTE_SIZE + 5ULL },
        /* The Uncompressed block finder only looks for non-final blocks. However, because of the byte-alignment
         * and the zero-padding it might give a false positive range even for a final uncompressed block!
         * In this case, the real offset is at exactly 98386 B. But this means that there 5 zero-padded bits
         * following that might get interpreted as the non-final uncompressed block signature 0b000! */
        { 98386ULL * BYTE_SIZE + 1ULL, 98386ULL * BYTE_SIZE + 5ULL },
    };
    testUncompressedBlockFinder( testsFolder / "random-128KiB.gz", expectedOffsetRanges );

    testDynamicHuffmanBlockFinder();
    testUncompressedBlockFinderAtStart();
    testPigzStringViewShortBoundary();
    testFixedSpacingGuessSchedule();
    testAdaptiveChunkSchedule();
    testAdaptiveChunkScheduleUpdate();
    testBgzfBlockFinderWithUnknownFileSize( testsFolder / "base64-32KiB.bgz" );

    std::cout << "Tests successful: " << ( gnTests - gnTestErrors ) << " / " << gnTests << "\n";

    return gnTestErrors == 0 ? 0 : 1;
}
