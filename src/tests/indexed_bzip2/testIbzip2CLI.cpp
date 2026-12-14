#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <core/FileUtils.hpp>
#include <core/TestHelpers.hpp>

#if !defined( _WIN32 )
    #include <fcntl.h>
    #include <unistd.h>
#endif

#define WITHOUT_MAIN
#include <ibzip2.cpp>
#undef WITHOUT_MAIN

#include "Bzip2TestHelpers.hpp"


namespace indexed_bzip2
{
using namespace rapidgzip;

struct CLIInvocation
{
    int exitCode{ 0 };
    std::string exceptionMessage;
};


/**
 * The CLI lets reader exceptions escape and main translates them into a nonzero exit code. Keep that behavior
 * observable here so that the CRC error message can be checked as well.
 */
CLIInvocation
callIbzip2CLICapturingException( const std::vector<std::string>& arguments )
{
    std::vector<const char*> rawArguments;
    rawArguments.reserve( arguments.size() + 1U );
    rawArguments.emplace_back( "./ibzip2" );
    for ( const auto& argument : arguments ) {
        rawArguments.emplace_back( argument.c_str() );
    }

    StreamInterceptor coutInterceptor{ std::cout };
    StreamInterceptor cerrInterceptor{ std::cerr };

    CLIInvocation result;
    try {
        result.exitCode = ibzip2CLI( static_cast<int>( rawArguments.size() ), rawArguments.data() );
    } catch ( const std::exception& exception ) {
        result.exitCode = 1;
        result.exceptionMessage = exception.what();
    }
    return result;
}


void
testOssAttributions()
{
    const auto yaml = callCLI( "./ibzip2", ibzip2CLI, { "--oss-attributions-yaml" } );
    REQUIRE_EQUAL( yaml.exitCode, 0 );
    REQUIRE( yaml.out.find( "root_name: indexed_bzip2" ) != std::string::npos );
    REQUIRE( yaml.out.find( "package_name: cxxopts" ) != std::string::npos );
    REQUIRE( yaml.out.find( "license: MIT" ) != std::string::npos );
    REQUIRE( yaml.out.find( "package_name: libsais" ) != std::string::npos );
    REQUIRE( yaml.out.find( "license: Apache-2.0 WITH LLVM-exception" ) != std::string::npos );
    REQUIRE( yaml.out.find( "package_name: toybox" ) != std::string::npos );
    REQUIRE( yaml.out.find( "license: 0BSD" ) != std::string::npos );
}


void
testCount( const std::filesystem::path& dataFolder )
{
    const auto compressedPath = ( dataFolder / "base64-256KiB.bz2" ).string();
    const auto data = readFile<std::vector<char> >( dataFolder / "base64-256KiB" );
    const auto lineCount = std::count( data.begin(), data.end(), '\n' );

    const auto count = callCLI( "./ibzip2", ibzip2CLI, { "--count", compressedPath } );
    REQUIRE_EQUAL( count.out, std::to_string( data.size() ) + "\n" );

    const auto lines = callCLI( "./ibzip2", ibzip2CLI, { "--count-lines", compressedPath } );
    REQUIRE_EQUAL( lines.out, std::to_string( lineCount ) + "\n" );

    const auto both = callCLI( "./ibzip2", ibzip2CLI, { "--count", "--count-lines", compressedPath } );
    REQUIRE_EQUAL( both.out, std::to_string( data.size() ) + " " + std::to_string( lineCount ) + "\n" );
}


#if !defined( _WIN32 )
void
testWriteFailure( const std::filesystem::path& dataFolder )
{
    if ( !std::filesystem::exists( "/dev/full" ) ) {
        return;
    }

    const auto compressedPath = ( dataFolder / "base64-256KiB.bz2" ).string();
    const ScopedStandardOutputRedirect redirect( "/dev/full" );
    const auto result = callCLI( "./ibzip2", ibzip2CLI, { "-d", "-c", compressedPath }, /* expectSuccess */ false );
    REQUIRE( result.exitCode != 0 );
    REQUIRE( result.err.find( "Could not write all the decoded data" ) != std::string::npos );
}
#endif


void
testRanges( const std::filesystem::path& dataFolder )
{
    const auto compressedPath = ( dataFolder / "base64-256KiB.bz2" ).string();
    const auto data = readFile<std::vector<char> >( dataFolder / "base64-256KiB" );
    const auto tmpFolder = createTemporaryDirectory( "indexed_bzip2.testIbzip2CLI" );
    const auto outputPath = ( tmpFolder.path() / "ranges.out" ).string();

    const std::vector<std::pair<size_t, size_t> > ranges = { { 100, 1000 }, { 1024, 4096 } };
    callCLI( "./ibzip2", ibzip2CLI,
             { "-d", "-f", "-o", outputPath, "--ranges", "100@1000,1024@4096", compressedPath } );

    const auto output = readFile<std::vector<char> >( outputPath );
    std::vector<char> expected;
    for ( const auto& [size, offset] : ranges ) {
        REQUIRE( offset + size <= data.size() );
        expected.insert( expected.end(), data.begin() + static_cast<std::ptrdiff_t>( offset ),
                         data.begin() + static_cast<std::ptrdiff_t>( offset + size ) );
    }
    REQUIRE_EQUAL( output.size(), expected.size() );
    REQUIRE( output == expected );

    const auto lineRange = callCLI( "./ibzip2", ibzip2CLI, { "--ranges", "1L@0", compressedPath },
                                    /* expectSuccess */ false );
    REQUIRE( lineRange.exitCode != 0 );
    REQUIRE( lineRange.err.find( "Line-based ranges are not supported for bzip2" ) != std::string::npos );
}


void
testRangeOffsetOverflow( const std::filesystem::path& dataFolder )
{
    const auto compressedPath = ( dataFolder / "base64-256KiB.bz2" ).string();
    const auto tmpFolder = createTemporaryDirectory( "indexed_bzip2.testIbzip2CLI" );
    const auto outputPath = ( tmpFolder.path() / "overflow.out" ).string();

    /* Offsets above LLONG_MAX used to wrap to a negative seek and silently read from offset 0. */
    for ( const auto* const offset : { "9223372036854775808", "18446744073709551615" } ) {
        const auto result = callCLI( "./ibzip2", ibzip2CLI,
                                     { "-d", "-o", outputPath, "--ranges", std::string( "10B@" ) + offset,
                                       compressedPath }, /* expectSuccess */ false );
        REQUIRE( result.exitCode != 0 );
        REQUIRE( !std::filesystem::exists( outputPath ) );
    }
}


void
testInputOutputAliasing( const std::filesystem::path& dataFolder )
{
    const auto tmpFolder = createTemporaryDirectory( "indexed_bzip2.testIbzip2CLI" );
    const auto compressedPath = ( tmpFolder.path() / "input.bz2" ).string();
    std::filesystem::copy_file( dataFolder / "base64-256KiB.bz2", compressedPath,
                                std::filesystem::copy_options::overwrite_existing );
    const auto compressed = readFile<std::vector<char> >( compressedPath );

    const std::vector<std::vector<std::string> > argumentLists = {
        { "-d", "-f", "-o", compressedPath, compressedPath },
        { "-f", "--export-index", compressedPath, compressedPath },
    };
    for ( const auto& arguments : argumentLists ) {
        const auto result = callCLI( "./ibzip2", ibzip2CLI, arguments, /* expectSuccess */ false );
        REQUIRE( result.exitCode != 0 );
        REQUIRE( result.err.find( "Refusing to overwrite the input" ) != std::string::npos );
    }

    REQUIRE( readFile<std::vector<char> >( compressedPath ) == compressed );
}


void
testDistinctOutputPaths( const std::filesystem::path& dataFolder )
{
    const auto compressedPath = ( dataFolder / "base64-256KiB.bz2" ).string();
    const auto tmpFolder = createTemporaryDirectory( "indexed_bzip2.testIbzip2CLI" );
    const auto outputPath = ( tmpFolder.path() / "aliased-output" ).string();

    for ( const auto& arguments : std::vector<std::vector<std::string> >{
            { "-d", "-o", outputPath, "-l", outputPath, compressedPath },
            { "-d", "-o", outputPath, "--export-index", outputPath, compressedPath } } ) {
        const auto result = callCLI( "./ibzip2", ibzip2CLI, arguments, /* expectSuccess */ false );
        REQUIRE( result.exitCode != 0 );
        REQUIRE( result.err.find( "same file" ) != std::string::npos );
        REQUIRE( !std::filesystem::exists( outputPath ) );
    }
}


void
testIndex( const std::filesystem::path& dataFolder )
{
    const auto compressedPath = ( dataFolder / "base64-256KiB.bz2" ).string();
    const auto data = readFile<std::vector<char> >( dataFolder / "base64-256KiB" );
    const auto tmpFolder = createTemporaryDirectory( "indexed_bzip2.testIbzip2CLI" );
    const auto indexPath = ( tmpFolder.path() / "base64-256KiB.index" ).string();
    const auto outputPath = ( tmpFolder.path() / "import.out" ).string();

    callCLI( "./ibzip2", ibzip2CLI, { "-f", "--export-index", indexPath, compressedPath } );
    REQUIRE( std::filesystem::is_regular_file( indexPath ) );
    const auto indexBytes = readFile<std::vector<char> >( indexPath );
    const std::string index( indexBytes.begin(), indexBytes.end() );
    REQUIRE( index.find( ',' ) != std::string::npos );

    callCLI( "./ibzip2", ibzip2CLI, { "-d", "-f", "-o", outputPath, "--import-index", indexPath, compressedPath } );
    REQUIRE( readFile<std::vector<char> >( outputPath ) == data );

    const auto count = callCLI( "./ibzip2", ibzip2CLI, { "--import-index", indexPath, "--count", compressedPath } );
    REQUIRE_EQUAL( count.out, std::to_string( data.size() ) + "\n" );

    const auto missing = callCLI( "./ibzip2", ibzip2CLI,
                                  { "--import-index", ( tmpFolder.path() / "missing.index" ).string(),
                                    "--count", compressedPath }, /* expectSuccess */ false );
    REQUIRE( missing.exitCode != 0 );
    REQUIRE( missing.err.find( "not found" ) != std::string::npos );

    const auto overwrite = callCLI( "./ibzip2", ibzip2CLI, { "--export-index", indexPath, compressedPath },
                                    /* expectSuccess */ false );
    REQUIRE( overwrite.exitCode != 0 );
    REQUIRE( overwrite.err.find( "already exists" ) != std::string::npos );
}


std::string
readTextFile( const std::string& path )
{
    const auto bytes = readFile<std::vector<char> >( path );
    return std::string( bytes.begin(), bytes.end() );
}


#ifdef LIBRAPIDARCHIVE_WITH_BZIP2_COMPRESSION
void
testCompressionIndex( const std::filesystem::path& dataFolder )
{
    const auto rawPath = ( dataFolder / "base64-256KiB" ).string();
    const auto data = readFile<std::vector<char> >( rawPath );
    const auto tmpFolder = createTemporaryDirectory( "indexed_bzip2.testIbzip2CLI" );
    const auto compressedPath = ( tmpFolder.path() / "compressed.bz2" ).string();
    const auto stdoutCompressedPath = ( tmpFolder.path() / "stdout.bz2" ).string();
    const auto writtenIndexPath = ( tmpFolder.path() / "written.index" ).string();
    const auto stdoutIndexPath = ( tmpFolder.path() / "stdout.index" ).string();
    const auto scannedIndexPath = ( tmpFolder.path() / "scanned.index" ).string();
    const auto decodedPath = ( tmpFolder.path() / "decoded" ).string();
    const auto emptyPath = ( tmpFolder.path() / "empty" ).string();
    const auto emptyCompressedPath = ( tmpFolder.path() / "empty.bz2" ).string();
    const auto emptyIndexPath = ( tmpFolder.path() / "empty.index" ).string();
    const auto emptyP1IndexPath = ( tmpFolder.path() / "empty-p1.index" ).string();

    /* Level 1 with the 80 kB raw chunk makes four worker streams, each exactly one block. */
    callCLI( "./ibzip2", ibzip2CLI, { "-z", "-f", "--level", "1", "-P", "2", "-o", compressedPath,
                                      "--export-index", writtenIndexPath, rawPath } );
    REQUIRE( std::filesystem::is_regular_file( compressedPath ) );
    REQUIRE( std::filesystem::is_regular_file( writtenIndexPath ) );

    callCLI( "./ibzip2", ibzip2CLI,
             { "-d", "-f", "-o", decodedPath, "--import-index", writtenIndexPath, compressedPath } );
    REQUIRE( readFile<std::vector<char> >( decodedPath ) == data );

    /* The in-memory scan must produce the same index as decoding the finished file. */
    callCLI( "./ibzip2", ibzip2CLI, { "-f", "--export-index", scannedIndexPath, compressedPath } );
    REQUIRE_EQUAL( readTextFile( writtenIndexPath ), readTextFile( scannedIndexPath ) );

    /* The compressed data may be written to stdout because the index is streamed from memory. */
#if !defined( _WIN32 )
    {
        const ScopedStandardOutputRedirect redirect( stdoutCompressedPath );
        callCLI( "./ibzip2", ibzip2CLI,
                 { "-z", "-f", "--level", "1", "-P", "2", "--stdout",
                   "--export-index", stdoutIndexPath, rawPath } );
    }
    REQUIRE( std::filesystem::file_size( stdoutCompressedPath ) > 0 );
    REQUIRE_EQUAL( readTextFile( stdoutIndexPath ), readTextFile( writtenIndexPath ) );
    callCLI( "./ibzip2", ibzip2CLI,
             { "-d", "-f", "-o", decodedPath, "--import-index", stdoutIndexPath, stdoutCompressedPath } );
    REQUIRE( readFile<std::vector<char> >( decodedPath ) == data );
#else
    (void)stdoutCompressedPath;
    (void)stdoutIndexPath;
#endif

    /* An empty input is written as one valid empty stream and has the single-entry empty index. */
    {
        std::ofstream file( emptyPath, std::ios_base::out | std::ios_base::binary );
    }
    callCLI( "./ibzip2", ibzip2CLI, { "-z", "-f", "-o", emptyCompressedPath,
                                      "--export-index", emptyIndexPath, emptyPath } );
    /* The empty stream has its EOS at bit 32 and the physical file end at bit 112. */
    REQUIRE_EQUAL( readTextFile( emptyIndexPath ), std::string( "32,0\n112,0\n" ) );
    callCLI( "./ibzip2", ibzip2CLI,
             { "-d", "-f", "-o", decodedPath, "--import-index", emptyIndexPath, emptyCompressedPath } );
    REQUIRE( readFile<std::vector<char> >( decodedPath ).empty() );

    /* A single-threaded scan records the EOS block at its actual bit offset instead of the (0,0) sentinel.
     * Both forms are valid empty-stream indexes. */
    callCLI( "./ibzip2", ibzip2CLI,
             { "-f", "-P", "1", "--export-index", emptyP1IndexPath, emptyCompressedPath } );
    /* BlockMap finalizes the stream with a file-end sentinel, matching the parallel reader. */
    REQUIRE_EQUAL( readTextFile( emptyP1IndexPath ), std::string( "32,0\n112,0\n" ) );
    callCLI( "./ibzip2", ibzip2CLI,
             { "-d", "-f", "-o", decodedPath, "--import-index", emptyP1IndexPath, emptyCompressedPath } );
    REQUIRE( readFile<std::vector<char> >( decodedPath ).empty() );
}


#endif


void
testStreamingOffsets( const std::filesystem::path& dataFolder )
{
    const auto compressedPath = ( dataFolder / "base64-256KiB.bz2" ).string();
    const auto data = readFile<std::vector<char> >( dataFolder / "base64-256KiB" );
    const auto tmpFolder = createTemporaryDirectory( "indexed_bzip2.testIbzip2CLI" );
    const auto listPath = ( tmpFolder.path() / "listed.index" ).string();
    const auto exportPath = ( tmpFolder.path() / "exported.index" ).string();
    const auto decodedPath = ( tmpFolder.path() / "decoded" ).string();

    /* -L is an alias for --export-index. Decode while writing the streamed index to a file. */
    callCLI( "./ibzip2", ibzip2CLI, { "-f", "-L", listPath, "-d", "-o", decodedPath, compressedPath } );
    REQUIRE( readFile<std::vector<char> >( decodedPath ) == data );

    /* A standalone export uses the same code path and must produce the same bytes. */
    callCLI( "./ibzip2", ibzip2CLI, { "-f", "--export-index", exportPath, compressedPath } );
    REQUIRE_EQUAL( readTextFile( listPath ), readTextFile( exportPath ) );

    /* The former --list-offsets spelling remains available as an alias. */
    callCLI( "./ibzip2", ibzip2CLI, { "-f", "--list-offsets", listPath, compressedPath } );
    REQUIRE_EQUAL( readTextFile( listPath ), readTextFile( exportPath ) );

    /* -p 0 selects automatic finder parallelism. */
    const auto autoParallelOffsetPath = ( tmpFolder.path() / "auto-parallel.offsets" ).string();
    const auto singleParallelOffsetPath = ( tmpFolder.path() / "single-parallel.offsets" ).string();
    callCLI( "./ibzip2", ibzip2CLI,
             { "-f", "-l", singleParallelOffsetPath, "-p", "1", compressedPath } );
    callCLI( "./ibzip2", ibzip2CLI,
             { "-f", "-l", autoParallelOffsetPath, "-p", "0", compressedPath } );
    REQUIRE_EQUAL( readTextFile( autoParallelOffsetPath ), readTextFile( singleParallelOffsetPath ) );

#if !defined( _WIN32 )
    /* A dash writes the index to stdout when the decoded data goes to a file. */
    const auto stdoutPath = ( tmpFolder.path() / "stdout.index" ).string();
    {
        const ScopedStandardOutputRedirect redirect( stdoutPath );
        callCLI( "./ibzip2", ibzip2CLI,
                 { "-f", "--export-index", "-", "-d", "-o", decodedPath, compressedPath } );
    }
    REQUIRE( readFile<std::vector<char> >( decodedPath ) == data );
    REQUIRE_EQUAL( readTextFile( stdoutPath ), readTextFile( listPath ) );

    /* A count must not be appended to an index written to stdout, and the index must stay usable. */
    const auto countIndexPath = ( tmpFolder.path() / "count.index" ).string();
    {
        const ScopedStandardOutputRedirect redirect( countIndexPath );
        const auto result = callCLI( "./ibzip2", ibzip2CLI,
                                     { "-P", "2", "--count", "--export-index", "-", compressedPath } );
        REQUIRE( result.err.find( std::to_string( data.size() ) ) != std::string::npos );
    }
    callCLI( "./ibzip2", ibzip2CLI,
             { "-d", "-f", "-o", decodedPath, "--import-index", countIndexPath, compressedPath } );
    REQUIRE( readFile<std::vector<char> >( decodedPath ) == data );

    /* Verbose block finding must not append its summary to offsets written to stdout. */
    const auto verboseStdoutPath = ( tmpFolder.path() / "verbose.stdout" ).string();
    {
        const ScopedStandardOutputRedirect redirect( verboseStdoutPath );
        const auto result = callCLI( "./ibzip2", ibzip2CLI,
                                     { "-v", "-l", "-", compressedPath } );
        REQUIRE( result.err.find( "Found" ) != std::string::npos );
    }
    const auto verboseStdout = readTextFile( verboseStdoutPath );
    REQUIRE( !verboseStdout.empty() );
    REQUIRE( verboseStdout.find( "Found" ) == std::string::npos );
#endif

    const auto invalidIoReadMethod = callCLI(
        "./ibzip2", ibzip2CLI, { "--io-read-method", "bogus", compressedPath }, /* expectSuccess */ false );
    REQUIRE( invalidIoReadMethod.exitCode != 0 );
    REQUIRE( invalidIoReadMethod.err.find( "Unknown I/O read method" ) != std::string::npos );
}

void
testDirectoryInput( const std::filesystem::path& dataFolder )
{
    const auto decompress = callCLI( "./ibzip2", ibzip2CLI, { "-d", "-c", dataFolder.string() },
                                     /* expectSuccess */ false );
    REQUIRE( decompress.exitCode != 0 );

    const auto compress = callCLI( "./ibzip2", ibzip2CLI, { "-z", "-c", dataFolder.string() },
                                   /* expectSuccess */ false );
    REQUIRE( compress.exitCode != 0 );
}


void
testSuffixOnlyInputName( const std::filesystem::path& dataFolder )
{
    const auto expected = readFile<std::vector<char> >( dataFolder / "base64-256KiB" );
    const auto tmpFolder = createTemporaryDirectory( "indexed_bzip2.testIbzip2CLI" );
    const auto inputPath = ( tmpFolder.path() / ".bz2" ).string();

    std::filesystem::copy_file( dataFolder / "base64-256KiB.bz2", inputPath,
                                std::filesystem::copy_options::overwrite_existing );
    callCLI( "./ibzip2", ibzip2CLI, { "-d", "-f", inputPath } );

    const auto outputPath = ( tmpFolder.path() / ".bz2.out" ).string();
    REQUIRE( std::filesystem::is_regular_file( outputPath ) );
    if ( std::filesystem::is_regular_file( outputPath ) ) {
        REQUIRE( readFile<std::vector<char> >( outputPath ) == expected );
    }
}


void
testTestOption( const std::filesystem::path& dataFolder )
{
    const auto compressedPath = ( dataFolder / "base64-256KiB.bz2" ).string();
    const auto compressed = readFile<std::vector<uint8_t> >( compressedPath );
    const auto expected = readFile<std::vector<char> >( dataFolder / "base64-256KiB" );
    const auto tmpFolder = createTemporaryDirectory( "indexed_bzip2.testIbzip2CLI" );

    /* A valid file must pass the integrity test. */
    callCLI( "./ibzip2", ibzip2CLI, { "--test", compressedPath } );

    /* --test must not discard output that was explicitly requested with -o. */
    const auto outputPath = ( tmpFolder.path() / "test-output" ).string();
    callCLI( "./ibzip2", ibzip2CLI, { "-d", "-f", "-o", outputPath, "--test", compressedPath } );
    REQUIRE( readFile<std::vector<char> >( outputPath ) == expected );

#if !defined( _WIN32 )
    /* --test must not discard output that was explicitly requested with -c. */
    const auto stdoutPath = ( tmpFolder.path() / "test-stdout" ).string();
    {
        const ScopedStandardOutputRedirect redirect( stdoutPath );
        callCLI( "./ibzip2", ibzip2CLI, { "-d", "-c", "--test", compressedPath } );
    }
    REQUIRE( readFile<std::vector<char> >( stdoutPath ) == expected );

    /* -p 0 selects the automatic finder parallelism; the decoded output must be unchanged. */
    {
        const ScopedStandardOutputRedirect redirect( stdoutPath );
        callCLI( "./ibzip2", ibzip2CLI, { "-d", "-c", "-p", "0", compressedPath } );
    }
    REQUIRE( readFile<std::vector<char> >( stdoutPath ) == expected );
#endif

    const auto writeBinaryFile =
        [&tmpFolder] ( const std::string&          name,
                       const std::vector<uint8_t>& data )
        {
            const auto path = ( tmpFolder.path() / name ).string();
            std::ofstream file( path, std::ios_base::out | std::ios_base::binary );
            file.write( reinterpret_cast<const char*>( data.data() ),
                        static_cast<std::streamsize>( data.size() ) );
            return path;
        };

    auto streamCorrupted = compressed;
    bzip2_test::corruptStreamCRC( streamCorrupted );
    const auto streamCorruptedPath = writeBinaryFile( "stream-crc-corrupted.bz2", streamCorrupted );

    const auto streamResult = callIbzip2CLICapturingException( { "--test", streamCorruptedPath } );
    REQUIRE( streamResult.exitCode != 0 );
    bzip2_test::requireStreamCRCError( streamResult.exceptionMessage );

    /* -t is the short form of --test and must also verify the per-block CRC. */
    auto blockCorrupted = compressed;
    bzip2_test::corruptBlockCRC( blockCorrupted );
    const auto blockCorruptedPath = writeBinaryFile( "block-crc-corrupted.bz2", blockCorrupted );

    const auto blockResult = callIbzip2CLICapturingException( { "-t", blockCorruptedPath } );
    REQUIRE( blockResult.exitCode != 0 );
    bzip2_test::requireBlockCRCError( blockResult.exceptionMessage );
}


#ifdef LIBRAPIDARCHIVE_WITH_BZIP2_COMPRESSION
void
testCompressionOutputPath()
{
    const auto tmpFolder = createTemporaryDirectory( std::filesystem::is_directory( "/dev/shm" )
                                                     ? "/dev/shm/ibzip2.testIbzip2CLI"
                                                     : "ibzip2.testIbzip2CLI" );
    const auto inputPath = tmpFolder.path() / "input.bz2";
    {
        std::ofstream file( inputPath );
        file << "Compression must append .bz2 instead of stripping the input suffix.\n";
    }

    const auto outputPath = inputPath.string() + ".bz2";
    callCLI( "./ibzip2", ibzip2CLI, { "-z", "-f", inputPath.string() } );
    REQUIRE( std::filesystem::is_regular_file( outputPath ) );
    REQUIRE( !std::filesystem::exists( tmpFolder.path() / "input" ) );
    REQUIRE( !std::filesystem::exists( tmpFolder.path() / "input.out" ) );
}
#endif
}  // namespace indexed_bzip2


int
main( int    argc,
      char** argv )
{
    if ( argc == 0 ) {
        std::cerr << "Expected at least the launch command as the first argument!\n";
        return 1;
    }

    using namespace indexed_bzip2;

    const std::string binaryFilePath( argv[0] );
    auto binaryFolder = std::filesystem::path( binaryFilePath ).parent_path().string();
    if ( binaryFolder.empty() ) {
        binaryFolder = ".";
    }
    const auto dataFolder =
        std::filesystem::path(
            findParentFolderContaining( binaryFolder, "src/tests/data/base64-256KiB.bz2" )
        ) / "src" / "tests" / "data";

    testOssAttributions();
    testCount( dataFolder );
#if !defined( _WIN32 )
    testWriteFailure( dataFolder );
#endif
    testRanges( dataFolder );
    testRangeOffsetOverflow( dataFolder );
    testDistinctOutputPaths( dataFolder );
    testInputOutputAliasing( dataFolder );
    testIndex( dataFolder );
    testStreamingOffsets( dataFolder );
#ifdef LIBRAPIDARCHIVE_WITH_BZIP2_COMPRESSION
    testCompressionIndex( dataFolder );
    testCompressionOutputPath();
#endif
    testTestOption( dataFolder );
    testSuffixOnlyInputName( dataFolder );
    testDirectoryInput( dataFolder );

    std::cout << "Tests successful: " << ( gnTests - gnTestErrors ) << " / " << gnTests << "\n";
    return gnTestErrors == 0 ? 0 : 1;
}
