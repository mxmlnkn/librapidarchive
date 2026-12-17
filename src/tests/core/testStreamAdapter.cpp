#include <algorithm>
#include <cstdio>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include <core/common.hpp>
#include <core/TestHelpers.hpp>
#include <filereader/BufferView.hpp>
#include <filereader/StreamAdapter.hpp>


using namespace rapidgzip;


void
testFileStream( const std::string& tmpFileContents,
                std::istream&      fileStream )
{
    std::string readData( 2 * tmpFileContents.size(), '\0' );

    /* Read everything without triggering EOF */
    {
        readData.assign( tmpFileContents.size(), '\0' );
        fileStream.read( readData.data(), readData.size() );
        const auto nBytesRead = static_cast<size_t>( fileStream.gcount() );
        REQUIRE_EQUAL( nBytesRead, std::min( tmpFileContents.size(), readData.size() ) );
        REQUIRE( std::equal( tmpFileContents.begin(), tmpFileContents.end(), readData.begin() ) );
        REQUIRE( !fileStream.eof() );
        REQUIRE_EQUAL( static_cast<size_t>( fileStream.tellg() ), tmpFileContents.size() );
        fileStream.seekg( 0 );
        REQUIRE_EQUAL( fileStream.tellg(), 0 );
    }

    /* Read everything */
    {
        readData.assign( 2 * tmpFileContents.size(), '\0' );
        fileStream.read( readData.data(), readData.size() );
        const auto nBytesRead = static_cast<size_t>( fileStream.gcount() );
        REQUIRE_EQUAL( nBytesRead, std::min( tmpFileContents.size(), readData.size() ) );
        REQUIRE( std::equal( tmpFileContents.begin(), tmpFileContents.end(), readData.begin() ) );
        REQUIRE( fileStream.eof() );
        /* In contrast to FileReader::tell, FileReaderStream::tellg returns -1 on eof! */
        REQUIRE_EQUAL( fileStream.tellg(), -1 );
    }

    /* Read second time after seeking to start */
    {
        readData.assign( 2 * tmpFileContents.size(), '\0' );

        fileStream.clear();  // Unset EOF state. seekg does not do it automatically unlike FileReader::seek
        fileStream.seekg( 0 );
        REQUIRE_EQUAL( fileStream.tellg(), 0 );

        fileStream.read( readData.data(), readData.size() );
        const auto nBytesRead = static_cast<size_t>( fileStream.gcount() );
        REQUIRE_EQUAL( nBytesRead, std::min( tmpFileContents.size(), readData.size() ) );
        REQUIRE( std::equal( tmpFileContents.begin(), tmpFileContents.end(), readData.begin() ) );

        REQUIRE( fileStream.eof() );
        /* In contrast to FileReader::tell, FileReaderStream::tellg returns -1 on eof! */
        REQUIRE_EQUAL( fileStream.tellg(), -1 );
    }

    const auto middleToEnd = tmpFileContents.size() / 2;
    const auto middle = tmpFileContents.size() - tmpFileContents.size() / 2;

    /* Read from middle. */
    {
        readData.assign( 1, '\0' );
        fileStream.clear();  // Unset EOF state. seekg does not do it automatically unlike FileReader::seek
        fileStream.seekg( -static_cast<long long int>( middleToEnd ), std::ios_base::end );
        REQUIRE_EQUAL( static_cast<size_t>( fileStream.tellg() ), middle );

        fileStream.read( readData.data(), readData.size() );
        const auto nBytesRead = static_cast<size_t>( fileStream.gcount() );
        REQUIRE_EQUAL( nBytesRead, size_t( 1 ) );
        REQUIRE( std::equal( tmpFileContents.end() - middleToEnd,
                             tmpFileContents.end() - middleToEnd + 1,
                             readData.begin() ) );
        REQUIRE_EQUAL( static_cast<size_t>( fileStream.tellg() ), middle + 1 );
    }
    {
        readData.assign( 1, '\0' );
        REQUIRE_EQUAL( static_cast<size_t>( fileStream.tellg() ), middle + 1 );
        fileStream.read( readData.data(), readData.size() );
        const auto nBytesRead = static_cast<size_t>( fileStream.gcount() );
        REQUIRE_EQUAL( nBytesRead, size_t( 1 ) );
        REQUIRE_EQUAL( tmpFileContents[middle + 1], readData[0] );
        REQUIRE_EQUAL( static_cast<size_t>( fileStream.tellg() ), middle + 2 );
    }

    /* Read multiple from middle. */
    {
        REQUIRE_EQUAL( static_cast<size_t>( fileStream.tellg() ), tmpFileContents.size() - middleToEnd + 2 );
        fileStream.seekg( -2, std::ios_base::cur );
        REQUIRE_EQUAL( static_cast<size_t>( fileStream.tellg() ), tmpFileContents.size() - middleToEnd );

        const auto sizeToRead = tmpFileContents.size() / 4;
        readData.assign( sizeToRead, '\0' );
        fileStream.read( readData.data(), readData.size() );
        const auto nBytesRead = static_cast<size_t>( fileStream.gcount() );
        REQUIRE_EQUAL( nBytesRead, std::min( tmpFileContents.size(), readData.size() ) );
        REQUIRE( std::equal( tmpFileContents.end() - middleToEnd,
                             tmpFileContents.end() - middleToEnd + sizeToRead,
                             readData.begin() ) );
    }

    /* Large relative seek. */
    {
        fileStream.seekg( -fileStream.tellg() + 1, std::ios_base::cur );
        REQUIRE_EQUAL( static_cast<size_t>( fileStream.tellg() ), size_t( 1 ) );

        readData.assign( 10'000, '\0' );
        fileStream.read( readData.data(), readData.size() );
        const auto nBytesRead = static_cast<size_t>( fileStream.gcount() );
        REQUIRE_EQUAL( nBytesRead, std::min( tmpFileContents.size(), readData.size() ) );
        REQUIRE( std::equal( tmpFileContents.begin() + 1,
                             tmpFileContents.begin() + 1 + readData.size(),
                             readData.begin() ) );
    }
}


void
testRelativeSeekWithEmptyBuffer( const std::vector<char>& fileContents )
{
    FileReaderStream fileStream( std::make_unique<BufferViewFileReader>( fileContents ) );

    /* Before the first read the get area is empty, but a relative seek must still apply its offset. */
    REQUIRE_EQUAL( static_cast<size_t>( fileStream.tellg() ), size_t( 0 ) );
    fileStream.seekg( 5, std::ios_base::cur );
    REQUIRE_EQUAL( static_cast<size_t>( fileStream.tellg() ), size_t( 5 ) );
    char byte{ 0 };
    fileStream.read( &byte, 1 );
    REQUIRE_EQUAL( static_cast<size_t>( fileStream.gcount() ), size_t( 1 ) );
    REQUIRE_EQUAL( byte, fileContents[5] );

    /* After an absolute seek the get area is empty again, so the offset applies to the new position. */
    fileStream.clear();
    fileStream.seekg( 100, std::ios_base::beg );
    REQUIRE_EQUAL( static_cast<size_t>( fileStream.tellg() ), size_t( 100 ) );
    fileStream.seekg( 5, std::ios_base::cur );
    REQUIRE_EQUAL( static_cast<size_t>( fileStream.tellg() ), size_t( 105 ) );
    fileStream.read( &byte, 1 );
    REQUIRE_EQUAL( byte, fileContents[105] );
}


void
testOverflowingRelativeSeek( const std::vector<char>& fileContents )
{
    for ( const auto offset : { std::numeric_limits<std::streamoff>::max(),
                                std::numeric_limits<std::streamoff>::lowest() } ) {
        FileReaderStream fileStream( std::make_unique<BufferViewFileReader>( fileContents ) );
        char byte{ 0 };
        fileStream.read( &byte, 1 );
        REQUIRE_EQUAL( byte, fileContents[0] );

        bool threw{ false };
        try {
            fileStream.seekg( offset, std::ios_base::cur );
        } catch ( const std::exception& ) {
            threw = true;
        }
        REQUIRE( threw || fileStream.fail() );

        fileStream.clear();
        fileStream.seekg( 0 );
        REQUIRE_EQUAL( static_cast<size_t>( fileStream.tellg() ), size_t( 0 ) );
        fileStream.read( &byte, 1 );
        REQUIRE_EQUAL( byte, fileContents[0] );
    }
}


int
main()
{
    std::stringstream result;
    for ( int i = 0; i < 10'000; ++i ) {
        result << i;
    }
    const auto tmpFileContentsString = result.str();

    result.seekg( 0 );
    testFileStream( tmpFileContentsString, result );

    std::vector<char> tmpFileContents{ tmpFileContentsString.begin(), tmpFileContentsString.end() };

    std::cerr << "Wrote " << formatBytes( tmpFileContents.size() ) << "\n";

    FileReaderStream fileStream( std::make_unique<BufferViewFileReader>( tmpFileContents ) );
    testFileStream( tmpFileContentsString, fileStream );
    testRelativeSeekWithEmptyBuffer( tmpFileContents );
    testOverflowingRelativeSeek( tmpFileContents );

    std::cout << "Tests successful: " << ( gnTests - gnTestErrors ) << " / " << gnTests << "\n";

    return gnTestErrors == 0 ? 0 : 1;
}
