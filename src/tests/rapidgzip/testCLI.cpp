#include <iostream>
#include <filesystem>
#include <set>
#include <stdexcept>
#include <string>

#if !defined( _WIN32 )
    #include <unistd.h>
#endif


namespace rapidgzip
{
std::ostream&
operator<<( std::ostream&           out,
            const std::set<size_t>& values )
{
    out << "{ ";
    for ( const auto& value : values ) {
        out << value << ", ";
    }
    out << "}";
    return out;
}
}  // namespace rapidgzip

#include <core/common.hpp>
#include <core/TestHelpers.hpp>
#define WITHOUT_MAIN
#include <rapidgzip.cpp>
#undef WITHOUT_MAIN


using namespace std::string_literals;

using namespace rapidgzip;


[[nodiscard]] std::vector<char>
createRandomWords( const size_t fileSize )
{
    static constexpr size_t WORD_SIZE{ 16 };
    std::vector<std::array<char, WORD_SIZE> > words( 32 );
    for ( auto& word : words ) {
        for ( auto& c : word ) {
            c = static_cast<char>( rand() );
        }
    }

    std::vector<char> result;
    result.reserve( fileSize );
    for ( size_t i = 0; i < fileSize; ) {
        const auto iWord = static_cast<size_t>( rand() ) % words.size();
        const auto& word = words[iWord];
        result.insert( result.end(), word.data(), word.data() + word.size() );
        i += words[iWord].size();
    }

    return result;
}


void
testCLI( const std::vector<std::string>& arguments,
         const std::filesystem::path&    outputFile,
         const std::vector<char>&        decompressed )
{
    const auto writeToStdout = contains( arguments, "--stdout" ) || contains( arguments, "-c" );
    const auto doDecompress = contains( arguments, "-d" )
                              || contains( arguments, "--decompress" )
                              || contains( arguments, "--ranges" );
    const auto expectOutputFile = doDecompress && !writeToStdout;
    if ( expectOutputFile ) {
        std::filesystem::remove( outputFile );
    }

    const auto result = callCLI( "./rapidgzip", rapidgzipCLI, arguments );
    const auto& coutIntercept = result.out;
    const auto& cerrIntercept = result.err;

    if ( expectOutputFile ) {
        REQUIRE( std::filesystem::is_regular_file( outputFile ) );
        if ( std::filesystem::is_regular_file( outputFile ) ) {
            const auto fileContents = readFile<std::vector<char> >( outputFile );
            REQUIRE_EQUAL( fileContents.size(), decompressed.size() );
            REQUIRE( fileContents == decompressed );
        }
    }

    if ( writeToStdout ) {
        const auto fileContents = coutIntercept;
        REQUIRE_EQUAL( fileContents.size(), decompressed.size() );
        REQUIRE( ( std::equal( fileContents.begin(), fileContents.end(), decompressed.begin(), decompressed.end() ) ) );
    }

    const auto doCount = contains( arguments, "--count" );
    const auto doCountLines = contains( arguments, "--count-lines" );

    /* Store copy to variable because "split" only works with views. */
    const auto output = writeToStdout ? cerrIntercept : coutIntercept;
    const auto lines = split( output, '\n' );
    if ( doCount ) {
        const auto searchString = ( doCountLines ? "Size: " : "" ) + std::to_string( decompressed.size() );
        const auto outputContainsCount = contains( lines, searchString );
        REQUIRE( outputContainsCount );
        if ( !outputContainsCount ) {
            std::cerr << "Lines: " << lines << "\n";
        }
    }

    if ( doCountLines ) {
        const auto lineCount = std::count( decompressed.begin(), decompressed.end(), '\n' );
        const auto searchString = ( doCount ? "Lines: " : "" ) + std::to_string( lineCount );
        const auto outputContainsCount = contains( lines, searchString );
        REQUIRE( outputContainsCount );
        if ( !outputContainsCount ) {
            std::cerr << "Lines: " << lines << "\n";
        }
    }
}


using ChosenIndexes = std::vector<std::set<size_t> >;


[[nodiscard]] ChosenIndexes
chooseFrom( const size_t nToChoose,
            const size_t nToChooseFrom )
{
    if ( nToChoose > nToChooseFrom ) {
        throw std::invalid_argument( "Not enough to choose from!" );
    }

    /* Idea: Choose one and combine with all combinations for choosing nToChoose - 1 from the remaining set. */

    const std::function<ChosenIndexes( size_t, const std::set<size_t>& )> chooseFromSetRecursively =
        [&chooseFromSetRecursively]
        ( size_t                  nToChooseRecursively,
          const std::set<size_t>& values )
        {
            ChosenIndexes result;
            if ( values.empty() || ( nToChooseRecursively == 0 ) ) {
                return result;
            }

            for ( const auto chosenValue : values ) {
                if ( nToChooseRecursively == 1 ) {
                    result.emplace_back( std::set<size_t>{ { chosenValue } } );
                    continue;
                }

                auto remainingValues = values;
                remainingValues.erase( chosenValue );
                auto subChoices = chooseFromSetRecursively( nToChooseRecursively - 1U, remainingValues );

                for ( auto& chosenRecursively : subChoices ) {
                    std::set<size_t> chosen = { chosenValue };
                    chosen.merge( chosenRecursively );
                    if ( std::find( result.begin(), result.end(), chosen ) == result.end() ) {
                        result.emplace_back( std::move( chosen ) );
                    }
                }
            }
            return result;
        };


    std::set<size_t> values;
    for ( size_t i = 0; i < nToChooseFrom; ++i ) {
        values.insert( i );
    }
    return chooseFromSetRecursively( nToChoose, values );
}


void
testChooseFrom()
{
    /* All those necessary parentheses and curly brackets are insane! */
    REQUIRE_EQUAL( ( chooseFrom( 0, 4 ) ), ( ChosenIndexes{} ) );
    REQUIRE_EQUAL( ( chooseFrom( 1, 4 ) ), ( ChosenIndexes{ { { { 0 } }, { { 1 } }, { { 2 } }, { { 3 } } } } ) );
    REQUIRE_EQUAL( ( chooseFrom( 2, 4 ) ), ( ChosenIndexes{ {
                                                 { { 0, 1 } }, { { 0, 2 } }, { { 0, 3 } },
                                                 { { 1, 2 } }, { { 1, 3 } },
                                                 { { 2, 3 } }
                                             } } ) );
    REQUIRE_EQUAL( ( chooseFrom( 3, 4 ) ), ( ChosenIndexes{ {
                                                 { { 0, 1, 2 } }, { { 0, 1, 3 } }, { { 0, 2, 3 } }, { { 1, 2, 3 } }
                                             } } ) );
    REQUIRE_EQUAL( ( chooseFrom( 4, 4 ) ), ( ChosenIndexes{ { { { 0, 1, 2, 3 } } } } ) );
}


using ArgumentLists = std::vector<std::vector<std::string> >;


[[nodiscard]] ArgumentLists
concatenateCombinations( const ArgumentLists& values )
{
    ArgumentLists combinations;
    for ( size_t nChoices = 1; nChoices <= values.size(); ++nChoices ) {
        for ( const auto& indexes : chooseFrom( nChoices, values.size() ) ) {
            std::vector<std::string> combination;
            combination.reserve( indexes.size() );
            for ( const auto i : indexes ) {
                const auto& value = values[i];
                combination.insert( combination.end(), value.begin(), value.end() );
            }
            combinations.emplace_back( std::move( combination ) );
        }
    }
    return combinations;
}


[[nodiscard]] ArgumentLists
concatenateChoices( const ArgumentLists& a,
                    const ArgumentLists& toAppend )
{
    if ( a.empty() ) {
        return toAppend;
    }

    if ( toAppend.empty() ) {
        return a;
    }

    ArgumentLists combinations;
    for ( const auto& arguments : toAppend ) {
        for ( auto combination : a ) {
            combination.insert( combination.end(), arguments.begin(), arguments.end() );
            combinations.emplace_back( std::move( combination ) );
        }
    }

    return combinations;
}


void
testConcatenateCombinations()
{
    /* Goddamn parentheses and curly brackets and even literals. Without using string literals, it seems that
     * one of the arguments gets interpreted as size or something; the second "c" simply gets lost!
     * No compiler warning whatsoever. */
    REQUIRE_EQUAL( ( concatenateCombinations( { { { "-a"s } }, { { "-b"s, "c"s } } } ) ),
                   ( ArgumentLists{ { "-a" }, { "-b", "c" }, { "-a", "-b", "c" } } ) );
}


void
testCountDoesNotPolluteStdout( const std::string&       compressedFilePath,
                               const std::vector<char>& decompressed );


void
testDashMeansStdinAndStdout( const std::string&       compressedFilePath,
                             const std::vector<char>& decompressed );


void
testTestOutput( const std::string&       compressedFilePath,
                const std::vector<char>& decompressed );


void
testCLI()
{
    /* Write to /dev/shm if possible because writing ~240 GB to any disk is probably not want you want for
     * a simple test and because my SSD locks up after some amount of write, which increases the test time. */
    const auto tmpFolder = createTemporaryDirectory( std::filesystem::is_directory( "/dev/shm" )
                                                     ? "/dev/shm/rapidgzip.testCLI"
                                                     : "rapidgzip.testCLI" );

    const auto filePath = tmpFolder.path() / "random-words";
    const auto compressedFilePath = ( tmpFolder.path() / "random-words.gz" ).string();
    const auto indexFilePath = ( tmpFolder.path() / "random-words.gz.index" ).string();

    const auto decompressed = createRandomWords( 128_Mi );  // Compresses to only ~8 MiB.
    const auto compressed = rapidgzip::compressWithZlib<std::vector<char> >( decompressed );
    {
        std::ofstream file( compressedFilePath, std::ios_base::out | std::ios_base::binary );
        file.write( compressed.data(), compressed.size() );
    }

    /* Create index for import tests. */
    callCLI( "./rapidgzip", rapidgzipCLI, { "--export-index"s, indexFilePath, compressedFilePath } );
    callCLI( "./rapidgzip", rapidgzipCLI,
             { "--export-index"s, indexFilePath + ".gztool", "--index-format"s, "gztool"s, compressedFilePath } );

    /* Re-exporting an index requires --force, like any other output file. */
    {
        const auto overwrite = callCLI( "./rapidgzip", rapidgzipCLI,
                                        { "--export-index"s, indexFilePath, compressedFilePath },
                                        /* expectSuccess */ false );
        REQUIRE( overwrite.exitCode != 0 );
        REQUIRE( overwrite.err.find( "already exists" ) != std::string::npos );

        callCLI( "./rapidgzip", rapidgzipCLI,
                 { "--force"s, "--export-index"s, indexFilePath, compressedFilePath } );
    }

#if !defined( _WIN32 )
    /* A dash writes the index to stdout, matching ibzip2. */
    const auto stdoutIndexPath = ( tmpFolder.path() / "random-words.gz.stdout.index" ).string();
    {
        const ScopedStandardOutputRedirect redirect( stdoutIndexPath );
        callCLI( "./rapidgzip", rapidgzipCLI, { "--export-index"s, "-", compressedFilePath } );
    }
    REQUIRE( std::filesystem::file_size( stdoutIndexPath ) > 0 );

    /* A count must not be appended to an index written to stdout, and the index must stay usable. */
    const auto countIndexPath = ( tmpFolder.path() / "random-words.gz.count.index" ).string();
    const auto countOutputPath = ( tmpFolder.path() / "random-words.gz.count.output" ).string();
    {
        const ScopedStandardOutputRedirect redirect( countIndexPath );
        const auto result = callCLI( "./rapidgzip", rapidgzipCLI,
                                     { "--export-index"s, "-", "--count"s, compressedFilePath } );
        REQUIRE( result.err.find( std::to_string( decompressed.size() ) ) != std::string::npos );
    }
    callCLI( "./rapidgzip", rapidgzipCLI,
             { "-d"s, "-f"s, "--import-index"s, countIndexPath, "-o"s, countOutputPath, compressedFilePath } );
    REQUIRE( readFile<std::vector<char> >( countOutputPath ) == decompressed );
#endif

    const auto testWithoutFile =
        [&] ( const std::vector<std::string>& arguments ) { testCLI( arguments, filePath, decompressed ); };

    const auto testFile =
        [&] ( std::vector<std::string> arguments ) {
            arguments.emplace_back( compressedFilePath );
            testCLI( arguments, /* expected output file (except for --stdout) */ filePath, decompressed );
            std::filesystem::remove( filePath );
        };

    testWithoutFile( { "--version" } );
    testWithoutFile( { "--oss-attributions" } );
    testWithoutFile( { "--help" } );

    const auto ossAttributionsYaml = callCLI( "./rapidgzip", rapidgzipCLI, { "--oss-attributions-yaml" } );
    REQUIRE_EQUAL( ossAttributionsYaml.exitCode, 0 );
    REQUIRE( ossAttributionsYaml.out.find( "root_name: rapidgzip" ) != std::string::npos );
    REQUIRE( ossAttributionsYaml.out.find( "package_name: toybox" ) != std::string::npos );
#ifdef ZLIB_COMPAT
    REQUIRE( ossAttributionsYaml.out.find( "  - package_name: zlib-ng\n" ) != std::string::npos );
#else
    REQUIRE( ossAttributionsYaml.out.find( "  - package_name: zlib\n" ) != std::string::npos );
#endif

    /* Special subcommand that will ignore most of the other output options. */
    testFile( { "--analyze" } );

    testTestOutput( compressedFilePath, decompressed );

    /* Test byte ranges */
    {
        std::vector<char> decompressedRanges;
        const std::vector<std::pair<size_t, size_t> > ranges = {
            { 1, 100 }, { 123, 2 }, { 10'000, 100 }, { 1024, 32ULL << 20U }
        };
        for ( const auto& [size, offset] : ranges ) {
            decompressedRanges.insert( decompressedRanges.end(),
                                       decompressed.begin() + offset,
                                       decompressed.begin() + offset + size );
        }
        testCLI( { "--ranges"s, "1@100,123@2,10000@100,1 KiB@32 MiB"s, compressedFilePath },
                 /* expected output file (except for --stdout) */ filePath, decompressedRanges );
        std::filesystem::remove( filePath );
    }

    /* Without --decompress, it only process the data without writing out the raw decompressed stream.
     * I think all of these combinations are valuable to test. */
    const ArgumentLists combinableActions = {
        { { "--count"s } },
        { { "--count-lines"s } },
        { { "--export-index"s, ( tmpFolder.path() / "index-file" ).string(), "--force" } },
        /* Any combination of --decompress with the three processing options
         * should be doable to implement because decompression requires holding all data,
         * which makes it trivial to do any post-processing on the data. */
        { { "--decompress"s } },
    };

    /* We probably should trim some of these combinations! E.g.
     * - only test with single action or all actions together
     * - Avoid redundant combinations such as -P 1 -P 4 ? */
    ArgumentLists combinableOptions;
    combinableOptions = concatenateChoices( combinableOptions, { { { "-P"s, "1"s } }, { { "-P"s, "4"s } } } );
    combinableOptions = concatenateChoices( combinableOptions, { {}, { { "--import-index"s, indexFilePath } } } );
#ifndef SHORT_TESTS
    combinableOptions = concatenateChoices( combinableOptions, { { { "--verify"s } }, { { "--no-verify"s } } } );
    combinableOptions = concatenateChoices( combinableOptions, {
        { { "--io-read-method"s, "sequential"s } },
        { { "--io-read-method"s, "pread"s } } } );
#endif

    ArgumentLists combinedArguments;

    const auto addTest =
        [&combinedArguments] ( std::vector<std::string> arguments ) {
            combinedArguments.emplace_back( std::move( arguments ) );
        };

    /* Test exporting of gztool index with and without line offsets. */
    addTest( { "--export-index"s, indexFilePath + ".gztool", "--index-format"s, "gztool"s, "--force" } );
    addTest( { "--export-index"s, indexFilePath + ".with-lines.gztool", "--index-format"s, "gztool-with-lines"s,
               "--force" } );

    /* Test index conversion. */
    addTest( { "--import-index"s, indexFilePath, "--export-index"s, indexFilePath + ".gztool",
               "--index-format"s, "gztool"s, "--force" } );
    addTest( { "--import-index"s, indexFilePath + ".gztool", "--export-index"s, indexFilePath + ".converted",
               "--index-format"s, "indexed_gzip"s, "--force" } );
    addTest( { "--import-index"s, indexFilePath + ".gztool", "--export-index"s, indexFilePath + ".converted",
               "--index-format"s, "gztool-with-lines"s, "--force" } );

    for ( const auto& actionArguments : concatenateCombinations( combinableActions ) ) {
        combinedArguments.emplace_back( actionArguments );
        for ( const auto& optionArguments : combinableOptions ) {
            auto arguments = actionArguments;
            arguments.insert( arguments.end(), optionArguments.begin(), optionArguments.end() );
            combinedArguments.emplace_back( arguments );
        }
    }

    for ( size_t i = 0; i < combinedArguments.size(); ++i ) {
        std::cout << "Testing CLI " << i << " out of " << combinedArguments.size() << ":";
        for ( const auto& argument : combinedArguments[i] ) {
            std::cout << " " << argument;
        }
        std::cout << std::endl;

        testFile( combinedArguments[i] );
    }

    /* Do everything all at once to --stdout.
     * @note Unfortunately the std::cout.rdbuf cannot capture the output caused by --stdout because
     *       the output is directly written to the stdout file descriptor without any std::cout call. */
    //const auto indexPath = ( tmpFolder.path() / "index-file" ).string();
    //testFile( { "--count", "--count-lines", "--decompress", "--export-index", indexPath, "--stdout" } );

    testDashMeansStdinAndStdout( compressedFilePath, decompressed );
    testCountDoesNotPolluteStdout( compressedFilePath, decompressed );
}


void
testTestOutput( const std::string&       compressedFilePath,
                const std::vector<char>& decompressed )
{
    const auto tmpFolder = createTemporaryDirectory( "rapidgzip.testCLI" );

    /* --test must not discard output that was explicitly requested with -o. */
    const auto outputPath = ( tmpFolder.path() / "test-output" ).string();
    callCLI( "./rapidgzip", rapidgzipCLI,
             { "-d", "-f", "-o", outputPath, "-t", compressedFilePath } );
    REQUIRE( readFile<std::vector<char> >( outputPath ) == decompressed );

#if !defined( _WIN32 )
    /* --test must not discard output that was explicitly requested with -c. */
    const auto stdoutPath = ( tmpFolder.path() / "test-stdout" ).string();
    {
        const ScopedStandardOutputRedirect outputRedirect( stdoutPath );
        callCLI( "./rapidgzip", rapidgzipCLI, { "-d", "-c", "-t", compressedFilePath } );
    }
    REQUIRE( readFile<std::vector<char> >( stdoutPath ) == decompressed );

    /* Without an explicit output, --test only verifies and writes nothing. */
    const auto testOnlyPath = ( tmpFolder.path() / "test-only" ).string();
    {
        const ScopedStandardOutputRedirect outputRedirect( testOnlyPath );
        callCLI( "./rapidgzip", rapidgzipCLI, { "-d", "-t", compressedFilePath } );
    }
    REQUIRE( std::filesystem::file_size( testOnlyPath ) == 0 );
#endif
}


void
testTestVerifiesImportedIndex( const std::filesystem::path& dataFolder )
{
    const auto compressedPath = ( dataFolder / "base64-256KiB.gz" ).string();
    const auto tmpFolder = createTemporaryDirectory( "rapidgzip.testCLI.test-index" );
    const auto corruptedPath = ( tmpFolder.path() / "corrupted.gz" ).string();
    const auto indexPath = corruptedPath + ".index";

    std::filesystem::copy_file( compressedPath, corruptedPath,
                                std::filesystem::copy_options::overwrite_existing );
    callCLI( "./rapidgzip", rapidgzipCLI, { "--export-index", indexPath, corruptedPath } );

    /* Corrupt the CRC32 field in the gzip footer but keep the file size and the ISIZE field intact.
     * cee5b3ed rejects an imported index whose compressed size exceeds the file before decoding, so a
     * truncated file no longer reaches the verifier. A corrupted CRC only fails checksum verification. */
    auto fileContents = readFile<std::vector<char> >( corruptedPath );
    REQUIRE( fileContents.size() > 8 );
    fileContents[fileContents.size() - 8] ^= 0x01;
    {
        std::ofstream file( corruptedPath, std::ios_base::out | std::ios_base::binary | std::ios_base::trunc );
        REQUIRE( file.good() );
        file.write( fileContents.data(), fileContents.size() );
    }
    REQUIRE_EQUAL( std::filesystem::file_size( corruptedPath ), fileContents.size() );

    /* --test must decode even when an imported index finalizes the block map, so that the checksum is
     * verified. An empty functor would only seek to the end and report success. Decoding without
     * --test succeeds when verification is explicitly disabled, proving the data is still decodable. */
    const auto testResult = callCLI( "./rapidgzip", rapidgzipCLI,
                                     { "-t", "--import-index", indexPath, corruptedPath },
                                     /* expectSuccess */ false );
    REQUIRE( testResult.exitCode != 0 );

    const auto outputPath = ( tmpFolder.path() / "decoded" ).string();
    callCLI( "./rapidgzip", rapidgzipCLI,
             { "-d", "--no-verify", "--import-index", indexPath, "-o", outputPath, corruptedPath } );
    REQUIRE( readFile<std::vector<char> >( outputPath )
             == readFile<std::vector<char> >( dataFolder / "base64-256KiB" ) );
}


void
testDashMeansStdinAndStdout( const std::string&       compressedFilePath,
                             const std::vector<char>& decompressed )
{
#if !defined( _WIN32 )
    const auto tmpFolder = createTemporaryDirectory( "rapidgzip.testCLI" );
    const auto outputPath = ( tmpFolder.path() / "stdout" ).string();
    const std::vector<std::vector<std::string> > argumentLists = {
        { "--decompress", "--stdout", "-" },
        { "--decompress", "-o", "-", "-" },
    };
    for ( const auto& arguments : argumentLists ) {
        ScopedStandardInputRedirect inputRedirect( compressedFilePath );
        ScopedStandardOutputRedirect outputRedirect( outputPath );
        callCLI( "./rapidgzip", rapidgzipCLI, arguments );
        const auto output = readFile<std::vector<char> >( outputPath );
        REQUIRE_EQUAL( output.size(), decompressed.size() );
        REQUIRE( output == decompressed );
    }
#endif
}


void
testCountDoesNotPolluteStdout( const std::string&       compressedFilePath,
                               const std::vector<char>& decompressed )
{
#if !defined( _WIN32 )
    const auto tmpFolder = createTemporaryDirectory( "rapidgzip.testCLI" );
    const auto outputPath = ( tmpFolder.path() / "stdout" ).string();

    ScopedStandardOutputRedirect redirect( outputPath );
    const auto result = callCLI( "./rapidgzip", rapidgzipCLI,
                                 { "--decompress", "--stdout", "--count", compressedFilePath } );

    /* The payload is written to the stdout file descriptor, while the count must go to stderr. */
    REQUIRE( result.out.empty() );
    REQUIRE( result.err.find( std::to_string( decompressed.size() ) ) != std::string::npos );

    const auto output = readFile<std::vector<char> >( outputPath );
    REQUIRE_EQUAL( output.size(), decompressed.size() );
    REQUIRE( output == decompressed );
#endif
}


void
testLineRanges( const std::filesystem::path& rootFolder,
                bool                         testWithIndex )
{
    const auto decompressedFilePath = ( rootFolder / "base64-256KiB" ).string();
    const auto compressedFilePath = decompressedFilePath + ".gz";
    const auto decompressed = readFile<std::vector<char> >( decompressedFilePath );

    std::vector<char> decompressedRanges;
    const std::vector<std::pair<size_t, size_t> > ranges = {
        { 1, 100 }, { 123, 2 }, { 3, 1024 }
    };
    static constexpr auto lineLength = 77U;
    for ( const auto& [lineCount, lineOffset] : ranges ) {
        const auto offset = lineOffset * lineLength;
        const auto size = lineCount * lineLength;
        decompressedRanges.insert( decompressedRanges.end(),
                                   decompressed.begin() + offset,
                                   decompressed.begin() + offset + size );
    }

    const auto tmpFolder = createTemporaryDirectory( "rapidgzip.testCLI" );
    const auto filePath = tmpFolder.path() / "decompressed";

    std::vector<std::string> arguments = {
        "--ranges"s, "1 L @ 100 L,123L@2L,3L@1 KiL"s, "-o", filePath.string(), compressedFilePath
    };
    if ( testWithIndex ) {
        const std::vector<std::string> importArguments = {
            "--import-index", compressedFilePath + ".gztool.with-lines.index"
        };
        arguments.insert( arguments.begin(), importArguments.begin(), importArguments.end() );
    }
    testCLI( arguments, /* expected output file (except for --stdout) */ filePath, decompressedRanges );
}


[[nodiscard]] std::string
removeBenchmarkProfile( std::string output )
{
    const auto profileHeader = output.find( "== Benchmark Profile" );
    if ( profileHeader == std::string::npos ) {
        return output;
    }

    const auto sectionStart = output.rfind( '\n', profileHeader );
    const auto nextSection = output.find( "\n== ", profileHeader );
    const auto eraseStart = sectionStart == std::string::npos ? 0 : sectionStart;
    const auto eraseEnd = nextSection == std::string::npos ? output.size() : nextSection + 1;
    output.erase( eraseStart, eraseEnd - eraseStart );
    return output;
}


void
testAnalyzeFeatureSelection( const std::filesystem::path& dataFolder )
{
    const auto compressedFilePath = ( dataFolder / "base64-256KiB.bgz" ).string();
    const auto npos = std::string::npos;

    const auto statsOnly =
        callCLI( "./rapidgzip", rapidgzipCLI,
                 { "--analyze", "--analyze-features", "block-stats,huffman-stats", compressedFilePath } );
    REQUIRE( statsOnly.out.find( "== Encoded Block Size Distribution ==" ) != npos );
    REQUIRE( statsOnly.out.find( "Count: " ) != npos );
    REQUIRE( statsOnly.out.find( "Deflate block:" ) == npos );
    REQUIRE( statsOnly.out.find( "Huffman Alphabets:" ) == npos );
    REQUIRE( statsOnly.out.find( "Gzip header:" ) == npos );
    REQUIRE( statsOnly.out.find( "== Benchmark Profile" ) == npos );

    const auto blockOnly =
        callCLI( "./rapidgzip", rapidgzipCLI, { "--analyze", "--analyze-features", "block-info", compressedFilePath } );
    REQUIRE( blockOnly.out.find( "Deflate block:" ) != npos );
    REQUIRE( blockOnly.out.find( "Huffman Alphabets:" ) == npos );
    REQUIRE( blockOnly.out.find( "== Encoded Block Size Distribution ==" ) == npos );
    REQUIRE( blockOnly.out.find( "Gzip header:" ) == npos );

    const auto relative =
        callCLI( "./rapidgzip", rapidgzipCLI,
                 { "--analyze", "--analyze-features", "+huffman-stats,-block-info", compressedFilePath } );
    REQUIRE( relative.out.find( "== Encoded Block Size Distribution ==" ) != npos );
    REQUIRE( relative.out.find( "Deflate block:" ) == npos );
    REQUIRE( relative.out.find( "Gzip header:" ) != npos );

    const auto impliedAnalyze =
        callCLI( "./rapidgzip", rapidgzipCLI, { "--analyze-features", "block-stats", compressedFilePath } );
    REQUIRE( impliedAnalyze.out.find( "== Encoded Block Size Distribution ==" ) != npos );

    const auto defaultFeatures = callCLI( "./rapidgzip", rapidgzipCLI, { "--analyze", compressedFilePath } );
    const auto allFeatures =
        callCLI( "./rapidgzip", rapidgzipCLI,
                 { "--analyze", "--analyze-features",
                   "block-info,huffman-info,block-stats,huffman-stats,stream-info,profile", compressedFilePath } );
    REQUIRE( defaultFeatures.out.find( "== Benchmark Profile" ) != npos );
    REQUIRE( allFeatures.out.find( "== Benchmark Profile" ) != npos );
    REQUIRE( removeBenchmarkProfile( defaultFeatures.out ) == removeBenchmarkProfile( allFeatures.out ) );
}


void
testVmspliceOptions( const std::filesystem::path& dataFolder )
{
    const auto compressedFilePath = ( dataFolder / "base64-256KiB.gz" ).string();

#ifdef LIBRAPIDARCHIVE_WITH_VMSPLICE
    callCLI( "./rapidgzip", rapidgzipCLI, { "--count", "--vmsplice", compressedFilePath } );
#else
    const auto requested = callCLI( "./rapidgzip", rapidgzipCLI,
                                    { "--count", "--vmsplice", compressedFilePath },
                                    /* expectSuccess */ false );
    REQUIRE( requested.exitCode != 0 );
    REQUIRE( requested.err.find( "without vmsplice support" ) != std::string::npos );
#endif
    callCLI( "./rapidgzip", rapidgzipCLI, { "--count", "--no-vmsplice", compressedFilePath } );

    const auto combined = callCLI( "./rapidgzip", rapidgzipCLI,
                                   { "--count", "--vmsplice", "--no-vmsplice", compressedFilePath },
                                   /* expectSuccess */ false );
    REQUIRE( combined.exitCode != 0 );
    REQUIRE( combined.err.find( "cannot be combined" ) != std::string::npos );
}


void
testInvalidArgumentsLeaveNoOutput( const std::filesystem::path& dataFolder )
{
    const auto compressedPath = ( dataFolder / "base64-256KiB.gz" ).string();
    const auto tmpFolder = createTemporaryDirectory( "rapidgzip.testCLI.invalid-args" );
    const auto outputPath = ( tmpFolder.path() / "output" ).string();

    const std::vector<std::vector<std::string> > argumentLists = {
        { "-d", "-o", outputPath, "--vmsplice", "--no-vmsplice", compressedPath },
        { "-d", "-o", outputPath, "--inflate-backend", "bogus", compressedPath },
        { "-d", "-o", outputPath, "--max-decompressed-chunk-size", "bogus", compressedPath },
        { "-d", "-o", outputPath, "--ranges", "0@9223372036854775808", compressedPath },
    #if SIZE_MAX <= UINT32_MAX
        { "-d", "-o", outputPath, "--chunk-size", "4194304", compressedPath },
    #endif
    };
    for ( const auto& arguments : argumentLists ) {
        const auto result = callCLI( "./rapidgzip", rapidgzipCLI, arguments, /* expectSuccess */ false );
        REQUIRE( result.exitCode != 0 );
        REQUIRE( !std::filesystem::exists( outputPath ) );
    }
}


void
testOutputPathDeduction( const std::filesystem::path& dataFolder )
{
    const auto tmpFolder = createTemporaryDirectory( std::filesystem::is_directory( "/dev/shm" )
                                                     ? "/dev/shm/rapidgzip.testCLI"
                                                     : "rapidgzip.testCLI" );
    const auto expected = readFile<std::vector<char> >( dataFolder / "base64-256KiB" );

    for ( const auto suffix : { "gz", "bgz", "zlib", "deflate", "bz2" } ) {
        const auto inputPath = tmpFolder.path() / ( std::string( "input." ) + suffix );
        std::filesystem::copy_file( dataFolder / ( std::string( "base64-256KiB." ) + suffix ), inputPath,
                                    std::filesystem::copy_options::overwrite_existing );

        const auto outputPath = tmpFolder.path() / "input";
        std::filesystem::remove( outputPath );
        callCLI( "./rapidgzip", rapidgzipCLI, { "-d", "-f", inputPath.string() } );
        REQUIRE( std::filesystem::is_regular_file( outputPath ) );
        REQUIRE( readFile<std::vector<char> >( outputPath ) == expected );
        std::filesystem::remove( outputPath );
    }

    /* An input named exactly like its suffix must not deduce an empty output path. */
    const auto suffixOnlyInputPath = tmpFolder.path() / ".gz";
    std::filesystem::copy_file( dataFolder / "base64-256KiB.gz", suffixOnlyInputPath,
                                std::filesystem::copy_options::overwrite_existing );
    callCLI( "./rapidgzip", rapidgzipCLI, { "-d", "-f", suffixOnlyInputPath.string() } );
    const auto fallbackOutputPath = tmpFolder.path() / ".gz.out";
    REQUIRE( std::filesystem::is_regular_file( fallbackOutputPath ) );
    if ( std::filesystem::is_regular_file( fallbackOutputPath ) ) {
        REQUIRE( readFile<std::vector<char> >( fallbackOutputPath ) == expected );
    }
}


void
testWriteOnlyOutputIsNotOverwritten( const std::filesystem::path& dataFolder )
{
#if !defined( _WIN32 )
    if ( ::geteuid() == 0 ) {
        /* Root can read a write-only file, so the permission setup would not exercise the check. */
        return;
    }

    const auto compressedPath = ( dataFolder / "base64-256KiB.gz" ).string();
    const auto tmpFolder = createTemporaryDirectory( "rapidgzip.testCLI.write-only" );
    const auto outputPath = ( tmpFolder.path() / "write-only.out" ).string();

    static constexpr std::string_view originalContents{ "must not be overwritten" };
    {
        std::ofstream file( outputPath, std::ios_base::out | std::ios_base::binary );
        file.write( originalContents.data(), originalContents.size() );
    }
    std::filesystem::permissions( outputPath,
                                  std::filesystem::perms::owner_write,
                                  std::filesystem::perm_options::replace );

    const auto result = callCLI( "./rapidgzip", rapidgzipCLI, { "-d", "-o", outputPath, compressedPath },
                                 /* expectSuccess */ false );
    REQUIRE( result.exitCode != 0 );
    REQUIRE( result.err.find( "already exists" ) != std::string::npos );

    std::filesystem::permissions( outputPath,
                                  std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                  std::filesystem::perm_options::add );
    const auto contents = readFile<std::vector<char> >( outputPath );
    REQUIRE( std::string( contents.begin(), contents.end() ) == originalContents );
#endif
}


void
testDistinctOutputPaths( const std::filesystem::path& dataFolder )
{
    const auto compressedPath = ( dataFolder / "base64-256KiB.gz" ).string();
    const auto tmpFolder = createTemporaryDirectory( "rapidgzip.testCLI.output-alias" );
    const auto outputPath = ( tmpFolder.path() / "aliased-output" ).string();

    const auto result = callCLI( "./rapidgzip", rapidgzipCLI,
                                 { "-d", "-o", outputPath, "--export-index", outputPath, compressedPath },
                                 /* expectSuccess */ false );
    REQUIRE( result.exitCode != 0 );
    REQUIRE( result.err.find( "same file" ) != std::string::npos );
    REQUIRE( !std::filesystem::exists( outputPath ) );

    /* The imported index must survive an aliased export. The export would otherwise be truncated before
     * decompressParallel reads the index. */
    const auto importedIndexPath = ( tmpFolder.path() / "imported-index" ).string();
    callCLI( "./rapidgzip", rapidgzipCLI, { "--export-index", importedIndexPath, compressedPath } );
    const auto indexSize = std::filesystem::file_size( importedIndexPath );
    const auto aliasResult = callCLI(
        "./rapidgzip", rapidgzipCLI,
        { "-t", "--import-index", importedIndexPath, "--export-index", importedIndexPath,
          "--force", compressedPath },
        /* expectSuccess */ false );
    REQUIRE( aliasResult.exitCode != 0 );
    REQUIRE( aliasResult.err.find( "same file" ) != std::string::npos );
    REQUIRE_EQUAL( std::filesystem::file_size( importedIndexPath ), indexSize );
}


void
testSingleCharacterMaxChunkSize( const std::filesystem::path& dataFolder )
{
    const auto compressedPath = ( dataFolder / "base64-256KiB.gz" ).string();
    const auto expected = readFile<std::vector<char> >( dataFolder / "base64-256KiB" );
    const auto tmpFolder = createTemporaryDirectory( "rapidgzip.testCLI.max-chunk-size" );

    for ( const auto* const value : { "8", "8B" } ) {
        const auto outputPath = ( tmpFolder.path() / ( std::string( "output-" ) + value ) ).string();
        callCLI( "./rapidgzip", rapidgzipCLI,
                 { "-d", "-f", "-o", outputPath, "--max-decompressed-chunk-size", value, compressedPath } );
        REQUIRE( readFile<std::vector<char> >( outputPath ) == expected );
    }
}


void
testInputOutputAliasing( const std::filesystem::path& dataFolder )
{
    const auto tmpFolder = createTemporaryDirectory( "rapidgzip.testCLI.input-alias" );

    const auto compressedPath = ( tmpFolder.path() / "input.gz" ).string();
    std::filesystem::copy_file( dataFolder / "base64-256KiB.gz", compressedPath,
                                std::filesystem::copy_options::overwrite_existing );
    const auto compressed = readFile<std::vector<char> >( compressedPath );

    const auto rawPath = ( tmpFolder.path() / "input.raw" ).string();
    std::filesystem::copy_file( dataFolder / "base64-256KiB", rawPath,
                                std::filesystem::copy_options::overwrite_existing );
    const auto raw = readFile<std::vector<char> >( rawPath );

    const std::vector<std::vector<std::string> > argumentLists = {
        { "-d", "-f", "-o", compressedPath, compressedPath },
        { "-z", "-f", "-o", rawPath, rawPath },
        { "-f", "--export-index", compressedPath, compressedPath },
    };
    for ( const auto& arguments : argumentLists ) {
        const auto result = callCLI( "./rapidgzip", rapidgzipCLI, arguments, /* expectSuccess */ false );
        REQUIRE( result.exitCode != 0 );
        REQUIRE( result.err.find( "Refusing to overwrite the input" ) != std::string::npos );
    }

    REQUIRE( readFile<std::vector<char> >( compressedPath ) == compressed );
    REQUIRE( readFile<std::vector<char> >( rawPath ) == raw );
}


void
testCompression( const std::filesystem::path& rootFolder )
{
    const auto inputPath = rootFolder / "base64-256KiB";
    const auto input = readFile<std::vector<uint8_t> >( inputPath );
    const auto tmpFolder = createTemporaryDirectory( "rapidgzip.testCLI.compression" );
    const auto bgzPath = tmpFolder.path() / "base64-256KiB.bgz";
    const auto outPath = tmpFolder.path() / "base64-256KiB.out";
    const auto callRapidgzip =
        [] ( const std::vector<std::string>& arguments, const bool expectSuccess = true )
        {
            return callCLI( "./rapidgzip", rapidgzipCLI, arguments, expectSuccess ).exitCode;
        };

    REQUIRE_EQUAL(
        callRapidgzip( { "-z", "-f", "-P", "2", "--block-size", "32",
                         "-o", bgzPath.string(), inputPath.string() } ),
        0 );
    REQUIRE( std::filesystem::exists( bgzPath.string() ) );
    REQUIRE_EQUAL( callRapidgzip( { "-d", "-f", "-o", outPath.string(), bgzPath.string() } ), 0 );
    REQUIRE( readFile<std::vector<uint8_t> >( outPath ) == input );

    const auto copyPath = tmpFolder.path() / "input.bin";
    std::filesystem::copy_file( inputPath, copyPath );
    REQUIRE_EQUAL(
        callRapidgzip( { "-z", "-f", "-P", "1", "--io-read-method", "locked-read", copyPath.string() } ),
        0 );
    REQUIRE( std::filesystem::exists( copyPath.string() + ".bgz" ) );
    REQUIRE_EQUAL( callRapidgzip( { "-d", "-f", "-o", outPath.string(), copyPath.string() + ".bgz" } ), 0 );
    REQUIRE( readFile<std::vector<uint8_t> >( outPath ) == input );

    REQUIRE( callRapidgzip( { "-z", "-d", "-f", "-o", outPath.string(), inputPath.string() },
                            /* expectSuccess */ false ) != 0 );

#ifdef LIBRAPIDARCHIVE_WITH_ISAL
    REQUIRE_EQUAL(
        callRapidgzip( { "-z", "-f", "-P", "2", "--block-size", "32",
                         "--compression-backend", "isal", "--level", "1",
                         "-o", bgzPath.string(), inputPath.string() } ),
        0 );
    REQUIRE_EQUAL( callRapidgzip( { "-d", "-f", "-o", outPath.string(), bgzPath.string() } ), 0 );
    REQUIRE( readFile<std::vector<uint8_t> >( outPath ) == input );

    /* The parallel CLI compression path must honor --compression-backend, not always use zlib. Build the
     * expected stream with the same block chunking and compare the exact bytes against both backends. */
    const auto compressWithBackend =
        [&] ( const BGZF::CompressionBackend backend )
        {
            auto inputFile = std::make_unique<StandardFileReader>( inputPath.string() );
            std::vector<uint8_t> stream;
            std::vector<uint8_t> blockBuffer( 32_Ki );
            while ( true ) {
                size_t bytesRead{ 0 };
                while ( bytesRead < blockBuffer.size() ) {
                    const auto nBytesRead = inputFile->read(
                        reinterpret_cast<char*>( blockBuffer.data() + bytesRead ), blockBuffer.size() - bytesRead );
                    if ( nBytesRead == 0 ) {
                        break;
                    }
                    bytesRead += nBytesRead;
                }
                if ( bytesRead == 0 ) {
                    break;
                }

                for ( const auto& block : BGZF::compressBlocks( blockBuffer.data(), bytesRead, 1, backend ) ) {
                    stream.insert( stream.end(), block.data.begin(), block.data.end() );
                }
                if ( bytesRead < blockBuffer.size() ) {
                    break;
                }
            }

            stream.insert( stream.end(), BGZF::END_OF_FILE_BLOCK.begin(), BGZF::END_OF_FILE_BLOCK.end() );
            return stream;
        };

    const auto isalStream = compressWithBackend( BGZF::CompressionBackend::ISAL );
    REQUIRE( readFile<std::vector<uint8_t> >( bgzPath ) == isalStream );
#endif
}


void
testLargeRangesAndBzip2SequentialFastPath( const std::filesystem::path& dataFolder )
{
    const auto expected = readFile<std::vector<char> >( dataFolder / "base64-256KiB" );
    const auto gzipPath = ( dataFolder / "base64-256KiB.gz" ).string();
    const auto bzip2Path = ( dataFolder / "base64-256KiB.bz2" ).string();
    const auto tmpFolder = createTemporaryDirectory( "rapidgzip.testCLI.large-ranges" );

    /* Range sizes and line counts beyond 32-bit SIZE_MAX must not be truncated to size_t. */
    const std::vector<std::string> rangeArguments = { "4294967301@0", "4294967301L@0L" };
    for ( size_t i = 0; i < rangeArguments.size(); ++i ) {
        const auto outputPath = ( tmpFolder.path() / ( "range-output-" + std::to_string( i ) ) ).string();
        callCLI( "./rapidgzip", rapidgzipCLI,
                 { "-d", "-f", "--ranges", rangeArguments[i], "-o", outputPath, gzipPath } );
        REQUIRE( readFile<std::vector<char> >( outputPath ) == expected );
    }

    /* The sequential fast path must fall back to the pipeline for bzip2, also in non-ISA-L builds. */
    const auto bzip2OutputPath = ( tmpFolder.path() / "bzip2-output" ).string();
    callCLI( "./rapidgzip", rapidgzipCLI, { "-d", "-f", "-P", "1", "-o", bzip2OutputPath, bzip2Path } );
    REQUIRE( readFile<std::vector<char> >( bzip2OutputPath ) == expected );

    const auto testResult = callCLI( "./rapidgzip", rapidgzipCLI, { "-d", "-t", "-P", "1", bzip2Path } );
    REQUIRE_EQUAL( testResult.exitCode, 0 );

    const auto countResult = callCLI( "./rapidgzip", rapidgzipCLI, { "--count", "-P", "1", bzip2Path } );
    REQUIRE_EQUAL( countResult.exitCode, 0 );
    REQUIRE( countResult.out.find( std::to_string( expected.size() ) ) != std::string::npos );
}


void
testOutputFileTruncation( const std::filesystem::path& dataFolder )
{
    const auto compressedPath = dataFolder / "base64-256KiB.gz";
    const auto expected = readFile<std::vector<char> >( dataFolder / "base64-256KiB" );
    const auto tmpFolder = createTemporaryDirectory( "rapidgzip.testCLI.truncation" );
    const auto truncatedPath = ( tmpFolder.path() / "truncated.gz" ).string();
    const auto outputPath = ( tmpFolder.path() / "output" ).string();

    const auto compressed = readFile<std::vector<char> >( compressedPath );
    REQUIRE( compressed.size() > 100 );
    {
        std::ofstream file( truncatedPath, std::ios_base::out | std::ios_base::binary );
        file.write( compressed.data(), static_cast<std::streamsize>( compressed.size() - 100 ) );
    }

    const auto sentinelSize = expected.size() + ( 1U << 20U );
    const std::vector<char> sentinel( sentinelSize, 'X' );
    {
        std::ofstream file( outputPath, std::ios_base::out | std::ios_base::binary );
        file.write( sentinel.data(), static_cast<std::streamsize>( sentinel.size() ) );
    }

    /* A decode that fails before writing any byte must keep the pre-existing output file untouched. */
    {
        const auto invalidPath = ( tmpFolder.path() / "invalid-input" ).string();
        {
            std::ofstream file( invalidPath, std::ios_base::out | std::ios_base::binary );
            const std::string garbage = "not a compressed file";
            file.write( garbage.data(), static_cast<std::streamsize>( garbage.size() ) );
        }
        const auto invalidResult = callCLI( "./rapidgzip", rapidgzipCLI,
                                            { "-d", "-f", "-o", outputPath, invalidPath },
                                            /* expectSuccess */ false );
        REQUIRE( invalidResult.exitCode != 0 );
        REQUIRE_EQUAL( static_cast<size_t>( std::filesystem::file_size( outputPath ) ), sentinelSize );
        const auto untouched = readFile<std::vector<char> >( outputPath );
        REQUIRE( std::equal( untouched.begin(), untouched.end(), sentinel.begin() ) );
    }

    /* A decode that fails after writing part of the stream must not keep the old pre-existing tail.
     * Use the custom backend because the ISA-L wrapper's mid-stream truncation handling is fixed separately. */
    const auto result = callCLI( "./rapidgzip", rapidgzipCLI,
                                 { "-d", "-f", "-o", outputPath, "-P", "1", "--chunk-size", "32",
                                   "--inflate-backend", "custom", truncatedPath },
                                 /* expectSuccess */ false );
    REQUIRE( result.exitCode != 0 );

    const auto writtenSize = static_cast<size_t>( std::filesystem::file_size( outputPath ) );
    REQUIRE( writtenSize > 0 );
    REQUIRE( writtenSize < sentinelSize );
    REQUIRE( writtenSize <= expected.size() );
    const auto written = readFile<std::vector<char> >( outputPath );
    REQUIRE_EQUAL( written.size(), writtenSize );
    REQUIRE( std::equal( written.begin(), written.end(), expected.begin() ) );

    /* A successful decode into a larger pre-existing file truncates to the decoded size. */
    {
        std::ofstream file( outputPath, std::ios_base::out | std::ios_base::binary );
        file.write( sentinel.data(), static_cast<std::streamsize>( sentinel.size() ) );
    }
    callCLI( "./rapidgzip", rapidgzipCLI, { "-d", "-f", "-o", outputPath, compressedPath.string() } );
    REQUIRE_EQUAL( std::filesystem::file_size( outputPath ), expected.size() );
    REQUIRE( readFile<std::vector<char> >( outputPath ) == expected );

#if !defined( _WIN32 )
    /* When stdout is redirected to the same file as -o, deduplication drops the second descriptor.
     * Failed decoding must still truncate the pre-existing tail through the reused output file. */
    const auto aliasedOutputPath = ( tmpFolder.path() / "aliased-stdout-output" ).string();
    {
        ScopedStandardOutputRedirect redirect( aliasedOutputPath );
        {
            std::ofstream file( aliasedOutputPath, std::ios_base::out | std::ios_base::binary );
            file.write( sentinel.data(), static_cast<std::streamsize>( sentinel.size() ) );
        }
        const auto aliasedResult = callCLI(
            "./rapidgzip", rapidgzipCLI,
            { "-d", "-f", "-c", "-o", aliasedOutputPath, "-P", "1", "--chunk-size", "32", truncatedPath },
            /* expectSuccess */ false );
        REQUIRE( aliasedResult.exitCode != 0 );

        const auto aliasedWrittenSize = static_cast<size_t>( std::filesystem::file_size( aliasedOutputPath ) );
        REQUIRE( aliasedWrittenSize > 0 );
        REQUIRE( aliasedWrittenSize < sentinelSize );
        REQUIRE( aliasedWrittenSize <= expected.size() );
        const auto aliasedWritten = readFile<std::vector<char> >( aliasedOutputPath );
        REQUIRE_EQUAL( aliasedWritten.size(), aliasedWrittenSize );
        REQUIRE( std::equal( aliasedWritten.begin(), aliasedWritten.end(), expected.begin() ) );
    }
#endif
}


int
main( int    argc,
      char** argv )
{
    if ( argc == 0 ) {
        std::cerr << "Expected at least the launch command as the first argument!\n";
        return 1;
    }

    testChooseFrom();
    testConcatenateCombinations();
    testCLI();

    const std::string binaryFilePath( argv[0] );
    auto binaryFolder = std::filesystem::path( binaryFilePath ).parent_path().string();
    if ( binaryFolder.empty() ) {
        binaryFolder = ".";
    }
    const auto rootFolder =
        static_cast<std::filesystem::path>(
            findParentFolderContaining( binaryFolder, "src/tests/data/base64-256KiB.bgz" )
        ) / "src" / "tests" / "data";

    testLineRanges( rootFolder, /* with imported index */ true );
    testLineRanges( rootFolder, /* with imported index */ false );
    testInvalidArgumentsLeaveNoOutput( rootFolder );
    testTestVerifiesImportedIndex( rootFolder );
    testAnalyzeFeatureSelection( rootFolder );
    testOutputPathDeduction( rootFolder );
    testWriteOnlyOutputIsNotOverwritten( rootFolder );
    testDistinctOutputPaths( rootFolder );
    testSingleCharacterMaxChunkSize( rootFolder );
    testInputOutputAliasing( rootFolder );
    testVmspliceOptions( rootFolder );
    testCompression( rootFolder );
    testLargeRangesAndBzip2SequentialFastPath( rootFolder );
    testOutputFileTruncation( rootFolder );

    std::cout << "Tests successful: " << ( gnTests - gnTestErrors ) << " / " << gnTests << "\n";

    return gnTestErrors == 0 ? 0 : 1;
}
