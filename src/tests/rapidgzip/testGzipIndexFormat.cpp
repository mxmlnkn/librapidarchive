#include <array>
#include <cstring>
#include <fstream>
#include <iostream>
#include <cstdint>
#include <limits>
#include <vector>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include <core/common.hpp>
#include <core/FileUtils.hpp>
#include <core/TestHelpers.hpp>
#include <filereader/BufferView.hpp>
#include <filereader/Standard.hpp>
#include <rapidgzip/IndexFileFormat.hpp>
#include <rapidgzip/ParallelGzipReader.hpp>
#include <rapidgzip/gzip/BgzfCompressor.hpp>


using namespace rapidgzip;


GzipIndex
testIndexRead( const std::filesystem::path& compressedPath,
               const std::filesystem::path& uncompressedPath,
               const std::filesystem::path& indexPath,
               const size_t                 expectedCheckpointSpacing,
               const size_t                 expectedCheckpointCount )
{
    auto index = readGzipIndex( std::make_unique<StandardFileReader>( indexPath.string() ),
                                /* This second argument is necessary when reading gztool indexes! */
                                std::make_unique<StandardFileReader>( compressedPath ) );

    REQUIRE_EQUAL( index.compressedSizeInBytes, std::filesystem::file_size( compressedPath ) );
    REQUIRE_EQUAL( index.uncompressedSizeInBytes, std::filesystem::file_size( uncompressedPath ) );

    REQUIRE_EQUAL( index.checkpointSpacing, expectedCheckpointSpacing );
    REQUIRE_EQUAL( index.checkpoints.size(), expectedCheckpointCount );

    REQUIRE( static_cast<bool>( index.windows ) );

    return index;
}


void
testIndexReadWrite( const std::filesystem::path& compressedPath,
                    const std::filesystem::path& uncompressedPath,
                    const std::filesystem::path& indexPath,
                    const size_t                 expectedCheckpointSpacing,
                    const size_t                 expectedCheckpointCount )
{
    const auto index = testIndexRead( compressedPath, uncompressedPath, indexPath,
                                      expectedCheckpointSpacing, expectedCheckpointCount );

    try
    {
        const auto tmpFolder = createTemporaryDirectory( "rapidgzip.testGzipIndexFormat" );
        const auto gzipIndexPath = tmpFolder.path() / "gzipindex";

        {
            const auto file = throwingOpen( gzipIndexPath, "wb" );
            const auto checkedWrite =
                [&file] ( const void* buffer, size_t size )
                {
                    if ( std::fwrite( buffer, 1, size, file.get() ) != size ) {
                        throw std::runtime_error( "Failed to write data to index!" );
                    }
                };

            using namespace std::string_literals;
            if ( endsWith( indexPath.string(), ".gztool.index"s )
                 || endsWith( indexPath.string(), ".gztool.with-lines.index"s ) )
            {
                gztool::writeGzipIndex( index, checkedWrite );
            } else {
                indexed_gzip::writeGzipIndex( index, checkedWrite );
            }
        }
        const auto rereadIndex = readGzipIndex( std::make_unique<StandardFileReader>( gzipIndexPath.string() ),
                                                /* This second argument is necessary when reading gztool indexes! */
                                                std::make_unique<StandardFileReader>( compressedPath.string() ) );

        REQUIRE_EQUAL( rereadIndex.compressedSizeInBytes, index.compressedSizeInBytes );
        REQUIRE_EQUAL( rereadIndex.uncompressedSizeInBytes, index.uncompressedSizeInBytes );
        REQUIRE_EQUAL( rereadIndex.checkpointSpacing, index.checkpointSpacing );
        REQUIRE_EQUAL( rereadIndex.windowSizeInBytes, index.windowSizeInBytes );
        REQUIRE_EQUAL( rereadIndex.hasLineOffsets, index.hasLineOffsets );
        REQUIRE_EQUAL( rereadIndex.newlineFormat, index.newlineFormat );

        REQUIRE( rereadIndex.checkpoints == index.checkpoints );

        REQUIRE_EQUAL( static_cast<bool>( rereadIndex.windows ), static_cast<bool>( index.windows ) );
        if ( rereadIndex.windows && index.windows ) {
            REQUIRE_EQUAL( rereadIndex.windows->size(), index.windows->size() );
            const auto& [_, windows] = index.windows->data();
            for ( const auto& [offset, window] : *windows ) {
                const auto rereadWindow = rereadIndex.windows->get( offset );
                if ( !rereadWindow ) {
                    std::cerr << "Failed to find offset " << offset << " in reread index!\n";
                    continue;
                }

                if ( static_cast<bool>( window ) != static_cast<bool>( rereadWindow ) ) {
                    std::stringstream message;
                    message << std::boolalpha << "Shared window has value: " << static_cast<bool>( window )
                            << " while reread shared window has value: " << static_cast<bool>( rereadWindow );
                    std::cerr << std::move( message ).str() << "\n";
                    continue;
                }

                if ( *window != *rereadWindow ) {
                    const auto a = window->decompress();
                    const auto b = rereadWindow->decompress();
                    if ( ( static_cast<bool>( a ) != static_cast<bool>( b ) )
                         || ( static_cast<bool>( a ) && static_cast<bool>( b ) && ( *a != *b ) ) )
                    {
                        std::cerr << "Window contents for offset " << offset << " differ!\n";
                        std::cerr << "Compressed window size: " << window->compressedSize()
                                  << " reread window: " << rereadWindow->compressedSize() << "\n";
                        if ( a && b ) {
                            std::cerr << "Decompressed window size: " << a->size()
                                      << " reread window: " << b->size() << "\n";
                        }
                    }
                }
            }
        }

        REQUIRE( rereadIndex == index );
    } catch ( const std::exception& exception ) {
        /* Note that the destructor for TemporaryDirectory might not be called for uncaught exceptions!
         * @see https://stackoverflow.com/questions/222175/why-destructor-is-not-called-on-exception */
        std::cerr << "Caught exception: " << exception.what() << "\n";
        REQUIRE( false );
    }
}


void
requireBgzfCheckpoints( const GzipIndex& index )
{
    /* The fixture has four records for the starts of blocks 1 to 4. The synthesized checkpoint is the first
     * deflate block at byte 18, directly after the 18-byte BGZF header. bgzip stores the gzip-member start
     * of the following blocks, so the parser adds the same header size to every stored record. */
    const std::array<std::pair<uint64_t, uint64_t>, 5> expected{ {
        { 18ULL * 8ULL, 0ULL },
        { ( 50482ULL + 18ULL ) * 8ULL, 65280ULL },
        { ( 100963ULL + 18ULL ) * 8ULL, 130560ULL },
        { ( 151448ULL + 18ULL ) * 8ULL, 195840ULL },
        { ( 201928ULL + 18ULL ) * 8ULL, 261120ULL },
    } };

    REQUIRE_EQUAL( index.checkpoints.size(), expected.size() );
    for ( size_t i = 0; i < expected.size(); ++i ) {
        REQUIRE_EQUAL( index.checkpoints[i].compressedOffsetInBits, expected[i].first );
        REQUIRE_EQUAL( index.checkpoints[i].uncompressedOffsetInBytes, expected[i].second );
    }
    REQUIRE_EQUAL( index.uncompressedSizeInBytes, uint64_t( 262144 ) );
}


void
testBgzfIndexReadsAllRecords( const std::filesystem::path& rootFolder )
{
    /* The parser used to consume only the first three of the four records, leaving the last one unvalidated. */
    const auto index = readGzipIndex(
        std::make_unique<StandardFileReader>( ( rootFolder / "base64-256KiB.bgz.gzi" ).string() ),
        std::make_unique<StandardFileReader>( ( rootFolder / "base64-256KiB.bgz" ).string() ) );

    requireBgzfCheckpoints( index );
}


void
testBgzfIndexWithStoredFirstBlock( const std::filesystem::path& rootFolder )
{
    /* Some writers store the stream start (0, 0), which duplicates the synthesized block-0 checkpoint. It
     * must be consumed but not appended, so that the remaining records still map to blocks 1 to 4. */
    const auto originalIndex = readFile<std::vector<char>>( ( rootFolder / "base64-256KiB.bgz.gzi" ).string() );
    REQUIRE( originalIndex.size() >= sizeof( uint64_t ) );

    const auto numberOfEntries = loadUnaligned<uint64_t>( originalIndex.data() );
    REQUIRE_EQUAL( numberOfEntries, uint64_t( 4 ) );

    std::vector<char> indexWithStart( originalIndex.size() + sizeof( uint64_t ) * 2U );
    const auto newNumberOfEntries = numberOfEntries + 1U;
    for ( size_t i = 0; i < sizeof( newNumberOfEntries ); ++i ) {
        indexWithStart[i] = static_cast<char>( ( newNumberOfEntries >> ( 8U * i ) ) & 0xFFU );
    }
    std::memset( indexWithStart.data() + sizeof( uint64_t ), 0, 2U * sizeof( uint64_t ) );
    std::memcpy( indexWithStart.data() + 3U * sizeof( uint64_t ),
                 originalIndex.data() + sizeof( uint64_t ),
                 originalIndex.size() - sizeof( uint64_t ) );

    const auto temporaryDirectory = createTemporaryDirectory( "rapidgzip.testBgzfIndexWithStoredFirstBlock" );
    const auto indexPath = std::filesystem::path( temporaryDirectory ) / "with-start.gzi";
    {
        std::ofstream indexFile( indexPath, std::ios_base::out | std::ios_base::binary );
        indexFile.write( indexWithStart.data(), static_cast<std::streamsize>( indexWithStart.size() ) );
    }

    const auto index = readGzipIndex(
        std::make_unique<StandardFileReader>( indexPath.string() ),
        std::make_unique<StandardFileReader>( ( rootFolder / "base64-256KiB.bgz" ).string() ) );

    requireBgzfCheckpoints( index );
}


void
testGztoolCheckpointAtDecodedEnd()
{
    /* The start of a trailing empty member has a decoded offset equal to the total uncompressed size while
     * still having a compressed offset before the file end. gztool cannot represent that seek point, so the
     * writer drops it. The checkpoint count and the written records have to use the same predicate. */
    GzipIndex index;
    index.compressedSizeInBytes = 1000;
    index.uncompressedSizeInBytes = 100;
    index.windowSizeInBytes = 32_Ki;
    index.hasLineOffsets = false;
    index.windows = std::make_shared<WindowMap>();
    index.checkpoints.reserve( 2 );

    auto& first = index.checkpoints.emplace_back();
    first.compressedOffsetInBits = 32;
    first.uncompressedOffsetInBytes = 0;
    index.windows->emplace( first.compressedOffsetInBits, {}, CompressionType::NONE );

    auto& trailingEmptyMember = index.checkpoints.emplace_back();
    trailingEmptyMember.compressedOffsetInBits = 500 * 8U;
    trailingEmptyMember.uncompressedOffsetInBytes = index.uncompressedSizeInBytes;
    /* No window entry: the writer skips this checkpoint, so it must not require one. */

    std::vector<char> indexData;
    gztool::writeGzipIndex(
        index,
        [&indexData] ( const void* buffer, size_t size )
        {
            const auto* const bytes = reinterpret_cast<const char*>( buffer );
            indexData.insert( indexData.end(), bytes, bytes + size );
        } );

    const std::vector<uint8_t> archive( index.compressedSizeInBytes );
    const auto rereadIndex = readGzipIndex(
        std::make_unique<BufferViewFileReader>( indexData ),
        std::make_unique<BufferViewFileReader>( archive ) );

    REQUIRE_EQUAL( rereadIndex.uncompressedSizeInBytes, index.uncompressedSizeInBytes );
    REQUIRE_EQUAL( rereadIndex.checkpoints.size(), size_t( 1 ) );
    REQUIRE( rereadIndex.checkpoints.front() == first );
}


void
testGztoolNonMonotonicCheckpoint()
{
    /* gztool stores the uncompressed size after the checkpoint records. Appending an end checkpoint from
     * that size used to hide a last record whose decoded offset is past the file end, because the final range
     * check then only inspected the appended entry. */
    const auto appendBigEndian =
        [] ( std::vector<uint8_t>& data, auto value ) {
            for ( size_t i = 0; i < sizeof( value ); ++i ) {
                data.push_back( static_cast<uint8_t>( ( value >> ( 8 * ( sizeof( value ) - 1 - i ) ) ) & 0xFFU ) );
            }
        };

    std::vector<uint8_t> indexData( gztool::MAGIC_BYTES.begin(), gztool::MAGIC_BYTES.end() );
    indexData.push_back( 'X' );
    appendBigEndian( indexData, uint32_t( 0 ) );  // newline format
    appendBigEndian( indexData, uint64_t( 2 ) );  // checkpoint count
    appendBigEndian( indexData, uint64_t( 2 ) );  // expected checkpoint count

    const auto addCheckpoint =
        [&indexData, &appendBigEndian] ( uint64_t uncompressedOffset, uint64_t compressedOffset ) {
            appendBigEndian( indexData, uncompressedOffset );
            appendBigEndian( indexData, compressedOffset );
            appendBigEndian( indexData, uint32_t( 0 ) );  // compressed bit offset
            appendBigEndian( indexData, uint32_t( 0 ) );  // compressed window size
            appendBigEndian( indexData, uint64_t( 1 ) );  // line number
        };
    addCheckpoint( 0, 0 );
    addCheckpoint( 10000, 1 );
    appendBigEndian( indexData, uint64_t( 500 ) );  // uncompressed size, smaller than the last checkpoint
    appendBigEndian( indexData, uint64_t( 1 ) );    // trailing line count

    const std::vector<uint8_t> archive( 1000, 0 );

    bool threwInvalidArgument{ false };
    try {
        (void)readGzipIndex( std::make_unique<BufferViewFileReader>( indexData ),
                             std::make_unique<BufferViewFileReader>( archive ) );
    } catch ( const std::invalid_argument& ) {
        threwInvalidArgument = true;
    } catch ( const std::exception& exception ) {
        std::cerr << "Expected std::invalid_argument but caught: " << exception.what() << "\n";
    }
    REQUIRE( threwInvalidArgument );
}


void
testGztoolRoundTripOfConcatenatedStreams( const std::filesystem::path& rootFolder )
{
    for ( const auto& name : {
        "empty.gz",
        "1B-trailing-empty.gz",
        "empty-leading-1B.gz",
        "empty-empty.gz",
        "empty-empty-leading-1B.gz",
        "1B-trailing-empty-empty.gz",
        "empty-leading-1B-trailing-empty-empty.gz" } )
    {
        const auto compressed = readFile<std::vector<uint8_t> >( rootFolder / name );
        ParallelGzipReader reader( std::make_unique<BufferViewFileReader>( compressed ) );
        const auto index = reader.gzipIndex();

        std::vector<char> indexData;
        gztool::writeGzipIndex(
            index,
            [&indexData] ( const void* buffer, size_t size )
            {
                const auto* const bytes = reinterpret_cast<const char*>( buffer );
                indexData.insert( indexData.end(), bytes, bytes + size );
            } );

        const auto reread = readGzipIndex(
            std::make_unique<BufferViewFileReader>( indexData ),
            std::make_unique<BufferViewFileReader>( compressed ) );
        REQUIRE_EQUAL( reread.compressedSizeInBytes, index.compressedSizeInBytes );
        REQUIRE_EQUAL( reread.uncompressedSizeInBytes, index.uncompressedSizeInBytes );
    }
}


void
testBgzfIndexLittleEndian( const std::filesystem::path& rootFolder )
{
    /* The .gzi format is little-endian regardless of the host byte order. Write the entry count and one
     * record as explicit little-endian bytes, which must produce the same checkpoint as the native fixture. */
    const auto appendLittleEndian =
        [] ( std::vector<uint8_t>& data, uint64_t value ) {
            for ( size_t i = 0; i < sizeof( value ); ++i ) {
                data.push_back( static_cast<uint8_t>( ( value >> ( 8 * i ) ) & 0xFFU ) );
            }
        };

    std::vector<uint8_t> indexData;
    appendLittleEndian( indexData, 1 );      /* number of entries */
    appendLittleEndian( indexData, 50482 );  /* compressed offset */
    appendLittleEndian( indexData, 65280 );  /* uncompressed offset */

    const auto index = readGzipIndex(
        std::make_unique<BufferViewFileReader>( indexData ),
        std::make_unique<StandardFileReader>( ( rootFolder / "base64-256KiB.bgz" ).string() ) );

    REQUIRE_EQUAL( index.checkpoints.size(), size_t( 2 ) );
    REQUIRE_EQUAL( index.checkpoints[0].compressedOffsetInBits, uint64_t( 18 * 8 ) );
    REQUIRE_EQUAL( index.checkpoints[0].uncompressedOffsetInBytes, uint64_t( 0 ) );
    REQUIRE_EQUAL( index.checkpoints[1].compressedOffsetInBits, uint64_t( ( 50482 + 18 ) * 8 ) );
    REQUIRE_EQUAL( index.checkpoints[1].uncompressedOffsetInBytes, uint64_t( 65280 ) );
}


void
testEmptyBgzfIndexIsNotGztool()
{
    /* An empty BGZF index is a single zero 64-bit entry count, i.e., eight NUL bytes. That collides with
     * gztool's magic prefix, which is also eight NUL bytes, so the index used to be misrouted to gztool. */
    const std::vector<uint8_t> archive( BGZF::END_OF_FILE_BLOCK.begin(), BGZF::END_OF_FILE_BLOCK.end() );
    const std::vector<uint8_t> indexData( sizeof( uint64_t ), 0 );

    for ( const bool seekable : { true, false } ) {
        const auto index =
            seekable
            ? readGzipIndex( std::make_unique<BufferViewFileReader>( indexData ),
                             std::make_unique<BufferViewFileReader>( archive ) )
            : readGzipIndex( std::make_unique<NonSeekableFileReader>( std::vector<char>( indexData.begin(),
                                                                                         indexData.end() ) ),
                             std::make_unique<BufferViewFileReader>( archive ) );

        REQUIRE_EQUAL( index.uncompressedSizeInBytes, uint64_t( 0 ) );
        REQUIRE_EQUAL( index.compressedSizeInBytes, static_cast<uint64_t>( archive.size() ) );
    }
}


void
testBgzfUncompressedSizeOverflowIsRejected( const std::filesystem::path& rootFolder )
{
    auto indexData = readFile<std::vector<uint8_t> >( ( rootFolder / "base64-256KiB.bgz.gzi" ).string() );
    REQUIRE( indexData.size() >= sizeof( uint64_t ) );
    const auto numberOfEntries = loadUnaligned<uint64_t>( indexData.data() );
    REQUIRE( numberOfEntries > 0 );
    const auto lastRecordOffset = sizeof( uint64_t ) + ( numberOfEntries - 1U ) * 2U * sizeof( uint64_t );
    REQUIRE( lastRecordOffset + 2U * sizeof( uint64_t ) <= indexData.size() );
    const auto overflowingOffset = std::numeric_limits<uint64_t>::max() - 1U;
    for ( size_t i = 0; i < sizeof( overflowingOffset ); ++i ) {
        indexData[lastRecordOffset + sizeof( uint64_t ) + i] =
            static_cast<uint8_t>( ( overflowingOffset >> ( 8U * i ) ) & 0xFFU );
    }

    bool threw{ false };
    try {
        (void)readGzipIndex(
            std::make_unique<BufferViewFileReader>( indexData ),
            std::make_unique<StandardFileReader>( ( rootFolder / "base64-256KiB.bgz" ).string() ) );
    } catch ( const std::invalid_argument& ) {
        threw = true;
    }
    REQUIRE( threw );
}


void
testMalformedIndexSizes( const std::filesystem::path& rootFolder )
{
    const auto compressedPath = rootFolder / "base64-256KiB.gz";
    const auto bgzfPath = rootFolder / "base64-256KiB.bgz";

    const auto requireInvalidArgumentWithoutHugeAllocation =
        [&] ( const std::vector<uint8_t>& indexData,
              const std::filesystem::path&  archivePath,
              const bool                    requireInvalidArgument,
              const std::string&            description )
        {
            bool threw{ false };
            bool threwInvalidArgument{ false };
            bool threwAllocationError{ false };
            try {
                (void)readGzipIndex(
                    std::make_unique<BufferViewFileReader>( indexData ),
                    std::make_unique<StandardFileReader>( archivePath.string() ) );
            } catch ( const std::bad_alloc& ) {
                threwAllocationError = true;
            } catch ( const std::length_error& ) {
                threwAllocationError = true;
            } catch ( const std::invalid_argument& ) {
                threw = true;
                threwInvalidArgument = true;
            } catch ( const std::exception& ) {
                threw = true;
            }

            if ( threwAllocationError ) {
                std::cerr << description << " requested a huge allocation instead of failing at EOF!\n";
            }
            if ( requireInvalidArgument && !threwInvalidArgument ) {
                std::cerr << description << " did not throw std::invalid_argument!\n";
            }
            REQUIRE( threw );
            REQUIRE( !threwAllocationError );
            REQUIRE( !requireInvalidArgument || threwInvalidArgument );
        };

    /* indexed_gzip: 4-byte little-endian checkpoint count at offset 31. */
    {
        auto indexData = readFile<std::vector<uint8_t> >( rootFolder / "base64-256KiB.gz.index" );
        REQUIRE( indexData.size() > 35 );
        constexpr uint32_t HUGE_CHECKPOINT_COUNT = 0xFFFFFFFFU;
        for ( size_t i = 0; i < 4; ++i ) {
            indexData[31 + i] = static_cast<uint8_t>( ( HUGE_CHECKPOINT_COUNT >> ( 8 * i ) ) & 0xFFU );
        }
        requireInvalidArgumentWithoutHugeAllocation( indexData, compressedPath, false,
                                                     "indexed_gzip checkpoint count" );
    }

    /* gztool: big-endian 64-bit counts after the 16-byte header and the optional 4-byte newline format.
     * Each checkpoint record is 24 B header + optional compressed window. */
    {
        auto indexData = readFile<std::vector<uint8_t> >( rootFolder / "base64-256KiB.gz.gztool.with-lines.index" );
        REQUIRE( indexData.size() > 60 );
        REQUIRE_EQUAL( indexData[15], static_cast<uint8_t>( 'X' ) );
        constexpr size_t COUNT_OFFSET = 20;
        auto hugeCountData = indexData;
        for ( size_t i = 0; i < 8; ++i ) {
            hugeCountData[COUNT_OFFSET + i] = 0xFF;
            hugeCountData[COUNT_OFFSET + 8 + i] = 0xFF;
        }
        requireInvalidArgumentWithoutHugeAllocation( hugeCountData, compressedPath, false, "gztool checkpoint count" );

        /* The first record starts after both counts. Its compressed window size is the last 4 bytes. */
        auto hugeWindowData = indexData;
        constexpr size_t FIRST_WINDOW_SIZE_OFFSET = COUNT_OFFSET + 16 + 8 + 8 + 4;
        for ( size_t i = 0; i < 4; ++i ) {
            hugeWindowData[FIRST_WINDOW_SIZE_OFFSET + i] = 0xFF;
        }
        requireInvalidArgumentWithoutHugeAllocation( hugeWindowData, compressedPath, true,
                                                     "gztool compressed window size" );
    }

    /* bgzip .gzi: a little-endian uint64 count followed by (compressed, uncompressed) pairs.
     * Choose a count that wraps (2 * count + 1) * 8 to the real file size to exercise the old
     * file-size bypass before the huge allocation. */
    {
        auto indexData = readFile<std::vector<uint8_t> >( rootFolder / "base64-256KiB.bgz.gzi" );
        REQUIRE( indexData.size() % ( 2 * sizeof( uint64_t ) ) == sizeof( uint64_t ) );
        const auto numberOfValues = indexData.size() / sizeof( uint64_t );
        const auto wrappedNumberOfEntries = ( numberOfValues - 1 ) / 2;
        const auto hugeCount = ( 1ULL << 60U ) + wrappedNumberOfEntries;
        for ( size_t i = 0; i < 8; ++i ) {
            indexData[i] = static_cast<uint8_t>( ( hugeCount >> ( 8 * i ) ) & 0xFFU );
        }
        requireInvalidArgumentWithoutHugeAllocation( indexData, bgzfPath, false, "bgzip checkpoint count" );

        /* A raw checkpoint offset that overflows when adding the gzip header and converting to bits. */
        auto offsetData = readFile<std::vector<uint8_t> >( rootFolder / "base64-256KiB.bgz.gzi" );
        constexpr uint64_t HUGE_OFFSET = ( 1ULL << 61U ) - 2U;
        for ( size_t i = 0; i < 8; ++i ) {
            offsetData[8 + i] = static_cast<uint8_t>( ( HUGE_OFFSET >> ( 8 * i ) ) & 0xFFU );
        }
        requireInvalidArgumentWithoutHugeAllocation( offsetData, bgzfPath, true, "bgzip checkpoint offset overflow" );
    }
}


void
testCraftedIndexedGzipIndexes()
{
    const auto appendLittleEndian =
        [] ( std::vector<uint8_t>& data, auto value ) {
            for ( size_t i = 0; i < sizeof( value ); ++i ) {
                data.push_back( static_cast<uint8_t>( ( value >> ( 8 * i ) ) & 0xFFU ) );
            }
        };

    const auto makeHeader =
        [&] ( const uint64_t compressedSize,
              const uint64_t uncompressedSize,
              const uint32_t checkpointCount )
        {
            std::vector<uint8_t> data{ 'G', 'Z', 'I', 'D', 'X', 1, 0 };
            appendLittleEndian( data, compressedSize );
            appendLittleEndian( data, uncompressedSize );
            appendLittleEndian( data, uint32_t( 1 ) );   // checkpoint spacing
            appendLittleEndian( data, uint32_t( 32_Ki ) ); // window size
            appendLittleEndian( data, checkpointCount );
            return data;
        };

    const auto requireInvalidArgument =
        [&] ( const std::vector<uint8_t>& indexData,
              const std::string&            description )
        {
            bool threwInvalidArgument{ false };
            bool threwAllocationError{ false };
            try {
                (void)readGzipIndex( std::make_unique<BufferViewFileReader>( indexData ) );
            } catch ( const std::bad_alloc& ) {
                threwAllocationError = true;
            } catch ( const std::length_error& ) {
                threwAllocationError = true;
            } catch ( const std::invalid_argument& ) {
                threwInvalidArgument = true;
            } catch ( const std::exception& ) {}

            if ( !threwInvalidArgument || threwAllocationError ) {
                std::cerr << description << " did not fail with std::invalid_argument without huge allocation!\n";
            }
            REQUIRE( threwInvalidArgument );
            REQUIRE( !threwAllocationError );
        };

    /* A compressed offset that overflows when converted to bits must be rejected. */
    {
        constexpr uint64_t MAX_OFFSET = std::numeric_limits<uint64_t>::max() / 8U;
        auto indexData = makeHeader( std::numeric_limits<uint64_t>::max(), 1, 1 );
        appendLittleEndian( indexData, MAX_OFFSET + 1U );
        appendLittleEndian( indexData, uint64_t( 0 ) );
        indexData.push_back( 0 );  // bit offset
        indexData.push_back( 0 );  // no window data
        requireInvalidArgument( indexData, "indexed_gzip bit-offset overflow" );
    }

    /* Many checkpoints with the data flag set must not allocate window memory before the index runs out. */
    {
        constexpr uint32_t CHECKPOINT_COUNT = 4096;
        auto indexData = makeHeader( CHECKPOINT_COUNT + 1U, CHECKPOINT_COUNT, CHECKPOINT_COUNT );
        for ( uint32_t i = 0; i < CHECKPOINT_COUNT; ++i ) {
            appendLittleEndian( indexData, uint64_t( i ) );  // compressed offset
            appendLittleEndian( indexData, uint64_t( i ) );  // uncompressed offset
            indexData.push_back( 0 );                       // bit offset
            indexData.push_back( 1 );                       // data flag: window present
        }
        requireInvalidArgument( indexData, "indexed_gzip window amplification" );
    }
}


void
testWriteGzipIndexRejectsNullWindows()
{
    GzipIndex index;
    index.compressedSizeInBytes = 100;
    index.uncompressedSizeInBytes = 10;
    index.checkpoints.emplace_back();
    index.windows.reset();

    const auto requireInvalidArgument =
        [] ( const auto& write )
        {
            bool threwInvalidArgument{ false };
            try {
                write();
            } catch ( const std::invalid_argument& ) {
                threwInvalidArgument = true;
            }
            REQUIRE( threwInvalidArgument );
        };

    const auto ignoreBytes = [] ( const void*, size_t ) {};
    requireInvalidArgument( [&] () { indexed_gzip::writeGzipIndex( index, ignoreBytes ); } );
    requireInvalidArgument( [&] () { gztool::writeGzipIndex( index, ignoreBytes ); } );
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
    auto binaryFolder = std::filesystem::path( binaryFilePath ).parent_path().string();
    if ( binaryFolder.empty() ) {
        binaryFolder = ".";
    }
    const auto rootFolder =
        static_cast<std::filesystem::path>(
            findParentFolderContaining( binaryFolder, "src/tests/data/base64-256KiB.bgz" )
        ) / "src" / "tests" / "data";

    using namespace std::string_literals;
    testIndexReadWrite( rootFolder / "base64-256KiB.gz",
                        rootFolder / "base64-256KiB",
                        rootFolder / "base64-256KiB.gz.index",
                        64_Ki, 5U );

    testIndexReadWrite( rootFolder / "base64-256KiB.gz",
                        rootFolder / "base64-256KiB",
                        rootFolder / "base64-256KiB.gz.gztool.index",
                        0, 5U );

    testIndexReadWrite( rootFolder / "base64-256KiB.gz",
                        rootFolder / "base64-256KiB",
                        rootFolder / "base64-256KiB.gz.gztool.with-lines.index",
                        0, 9U );

    testIndexRead( rootFolder / "base64-256KiB.bgz",
                   rootFolder / "base64-256KiB",
                   rootFolder / "base64-256KiB.bgz.gzi",
                   0, 5U );

    testBgzfIndexReadsAllRecords( rootFolder );
    testBgzfIndexWithStoredFirstBlock( rootFolder );
    testBgzfIndexLittleEndian( rootFolder );
    testEmptyBgzfIndexIsNotGztool();
    testGztoolCheckpointAtDecodedEnd();
    testGztoolNonMonotonicCheckpoint();
    testGztoolRoundTripOfConcatenatedStreams( rootFolder );
    testMalformedIndexSizes( rootFolder );
    testBgzfUncompressedSizeOverflowIsRejected( rootFolder );
    testCraftedIndexedGzipIndexes();
    testWriteGzipIndexRejectsNullWindows();

    std::cout << "Tests successful: " << ( gnTests - gnTestErrors ) << " / " << gnTests << "\n";

    return gnTestErrors == 0 ? 0 : 1;
}
