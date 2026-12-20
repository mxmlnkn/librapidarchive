#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
    #include <fcntl.h>
    #include <unistd.h>
#endif

#include <core/FileUtils.hpp>
#include <core/TestHelpers.hpp>
#include <filereader/Buffered.hpp>
#include <filereader/BufferView.hpp>
#include <filereader/FileReader.hpp>
#include <filereader/Shared.hpp>
#include <core/BitStringFinder.hpp>
#include <filereader/SinglePass.hpp>
#include <filereader/Standard.hpp>


using namespace rapidgzip;


class FailingReadFileReader final :
    public FileReader
{
public:
    void
    close() override
    {
        m_closed = true;
    }

    [[nodiscard]] bool
    closed() const override
    {
        return m_closed;
    }

    [[nodiscard]] bool
    eof() const override
    {
        return false;
    }

    [[nodiscard]] bool
    fail() const override
    {
        return true;
    }

    [[nodiscard]] int
    fileno() const override
    {
        return -1;
    }

    [[nodiscard]] bool
    seekable() const override
    {
        return false;
    }

    [[nodiscard]] size_t
    read( char*,
          size_t ) override
    {
        return 0;
    }

    uintmax_t
    seek( long long int, int ) override
    {
        throw std::logic_error( "FailingReadFileReader cannot seek!" );
    }

    [[nodiscard]] std::optional<uintmax_t>
    size() const override
    {
        return std::nullopt;
    }

    [[nodiscard]] uintmax_t
    tell() const override
    {
        return 0;
    }

    void
    clearerr() override
    {}

private:
    bool m_closed{ false };
};


class FixedSizeFileReader final :
    public FileReader
{
public:
    explicit FixedSizeFileReader( const uintmax_t size ) :
        m_size( size )
    {}

    void
    close() override
    {
        m_closed = true;
    }

    [[nodiscard]] bool
    closed() const override
    {
        return m_closed;
    }

    [[nodiscard]] bool
    eof() const override
    {
        return false;
    }

    [[nodiscard]] bool
    fail() const override
    {
        return false;
    }

    [[nodiscard]] int
    fileno() const override
    {
        return -1;
    }

    [[nodiscard]] bool
    seekable() const override
    {
        return true;
    }

    [[nodiscard]] size_t
    read( char*,
          size_t ) override
    {
        return 0;
    }

    uintmax_t
    seek( long long int offset,
          int           origin ) override
    {
        return effectiveOffset( offset, origin );
    }

    [[nodiscard]] std::optional<uintmax_t>
    size() const override
    {
        return m_size;
    }

    [[nodiscard]] uintmax_t
    tell() const override
    {
        return 0;
    }

    void
    clearerr() override
    {}

private:
    uintmax_t m_size{ 0 };
    bool m_closed{ false };
};


class BlockingFileReader final :
    public FileReader
{
public:
    explicit
    BlockingFileReader( std::vector<char> data = {} ) :
        m_data( std::move( data ) )
    {}

    void
    close() override
    {
        m_closed = true;
    }

    [[nodiscard]] bool
    closed() const override
    {
        return m_closed;
    }

    [[nodiscard]] bool
    eof() const override
    {
        return false;
    }

    [[nodiscard]] bool
    fail() const override
    {
        return false;
    }

    [[nodiscard]] int
    fileno() const override
    {
        return -1;
    }

    [[nodiscard]] bool
    seekable() const override
    {
        return false;
    }

    [[nodiscard]] size_t
    read( char*  buffer,
          size_t nMaxBytesToRead ) override
    {
        if ( m_position < m_data.size() ) {
            const auto nBytesRead = std::min( nMaxBytesToRead, m_data.size() - m_position );
            if ( buffer != nullptr ) {
                std::memcpy( buffer, m_data.data() + m_position, nBytesRead );
            }
            m_position += nBytesRead;
            return nBytesRead;
        }
        std::unique_lock lock( m_mutex );
        m_readStarted = true;
        m_readStartedCondition.notify_all();
        m_allowReadReturn.wait( lock, [this] () { return m_returnFromRead; } );
        return 0;
    }

    uintmax_t
    seek( long long int, int ) override
    {
        throw std::logic_error( "BlockingFileReader cannot seek!" );
    }

    [[nodiscard]] std::optional<uintmax_t>
    size() const override
    {
        return std::nullopt;
    }

    [[nodiscard]] uintmax_t
    tell() const override
    {
        return 0;
    }

    void
    clearerr() override
    {}

    void
    waitForReadToStart()
    {
        std::unique_lock lock( m_mutex );
        m_readStartedCondition.wait( lock, [this] () { return m_readStarted; } );
    }

    void
    returnFromRead()
    {
        const std::lock_guard lock( m_mutex );
        m_returnFromRead = true;
        m_allowReadReturn.notify_all();
    }

private:
    std::vector<char> m_data;
    size_t m_position{ 0 };
    std::mutex m_mutex;
    std::condition_variable m_readStartedCondition;
    std::condition_variable m_allowReadReturn;
    bool m_readStarted{ false };
    bool m_returnFromRead{ false };
    std::atomic<bool> m_closed{ false };
};


int gnCountingFileReaderDestructions = 0;


class CountingFileReader final :
    public FileReader
{
public:
    explicit
    CountingFileReader( bool seekable,
                        bool throwOnSize = false ) :
        m_seekable( seekable ),
        m_throwOnSize( throwOnSize )
    {}

    ~CountingFileReader() override
    {
        ++gnCountingFileReaderDestructions;
    }

    void
    close() override
    {
        m_closed = true;
    }

    [[nodiscard]] bool
    closed() const override
    {
        return m_closed;
    }

    [[nodiscard]] bool
    eof() const override
    {
        return true;
    }

    [[nodiscard]] bool
    fail() const override
    {
        return false;
    }

    [[nodiscard]] int
    fileno() const override
    {
        return -1;
    }

    [[nodiscard]] bool
    seekable() const override
    {
        return m_seekable;
    }

    [[nodiscard]] size_t
    read( char*, size_t ) override
    {
        return 0;
    }

    uintmax_t
    seek( long long int, int ) override
    {
        return 0;
    }

    [[nodiscard]] std::optional<uintmax_t>
    size() const override
    {
        if ( m_throwOnSize ) {
            throw std::runtime_error( "Simulated size failure" );
        }
        return m_seekable ? std::make_optional<uintmax_t>( 0 ) : std::nullopt;
    }

    [[nodiscard]] uintmax_t
    tell() const override
    {
        return 0;
    }

    void
    clearerr() override
    {}

private:
    const bool m_seekable;
    const bool m_throwOnSize;
    bool m_closed{ false };
};


std::string
fillFile( const std::string& fileName )
{
    std::stringstream result;

    std::ofstream outFile( fileName, std::ios_base::out | std::ios_base::binary );
    for ( int i = 0; i < 100; ++i ) {
        outFile << i;
        result << i;
    }

    return result.str();
}


void
testUniqueFilePointer( const std::string& tmpFileName,
                       const std::string& tmpFileContents )
{
    const auto file1 = throwingOpen( tmpFileName, "rb" );
    std::string readData( 2 * tmpFileContents.size(), '\0' );

    /* Read everything */
    {
        readData.assign( 2 * tmpFileContents.size(), '\0' );
        const auto nBytesRead = std::fread( readData.data(), 1 /* element size */, readData.size(), file1.get() );
        REQUIRE_EQUAL( nBytesRead, tmpFileContents.size() );
        REQUIRE( std::equal( tmpFileContents.begin(), tmpFileContents.end(), readData.begin() ) );
        REQUIRE( std::feof( file1.get() ) != 0 );
    }

    /* Read second time after seeking to start without clearing EOF */
    {
        readData.assign( 2 * tmpFileContents.size(), '\0' );
        fileSeek( file1.get(), 0, SEEK_SET );
        const auto nBytesRead = std::fread( readData.data(), 1 /* element size */, readData.size(), file1.get() );
        REQUIRE_EQUAL( nBytesRead, tmpFileContents.size() );
        REQUIRE( std::equal( tmpFileContents.begin(), tmpFileContents.end(), readData.begin() ) );
    }
}


void
testFileReader( const std::string& tmpFileContents,
                FileReader* const  fileReader )
{
    std::string readData( 2 * tmpFileContents.size(), '\0' );

    /* Read everything */
    {
        readData.assign( 2 * tmpFileContents.size(), '\0' );
        const auto nBytesRead = fileReader->read( readData.data(), readData.size() );
        REQUIRE_EQUAL( nBytesRead, std::min( tmpFileContents.size(), readData.size() ) );
        REQUIRE( std::equal( tmpFileContents.begin(), tmpFileContents.end(), readData.begin() ) );
        REQUIRE( fileReader->eof() != 0 );
        REQUIRE_EQUAL( fileReader->tell(), tmpFileContents.size() );
    }

    /* Read second time after seeking to start without clearing EOF */
    {
        readData.assign( 2 * tmpFileContents.size(), '\0' );

        fileReader->seekTo( 0 );
        REQUIRE_EQUAL( fileReader->tell(), size_t( 0 ) );

        const auto nBytesRead = fileReader->read( readData.data(), readData.size() );
        REQUIRE_EQUAL( nBytesRead, std::min( tmpFileContents.size(), readData.size() ) );
        REQUIRE( std::equal( tmpFileContents.begin(), tmpFileContents.end(), readData.begin() ) );

        REQUIRE_EQUAL( fileReader->tell(), tmpFileContents.size() );
    }

    /* Read from middle. */
    {
        readData.assign( 1, '\0' );
        fileReader->seek( -10, SEEK_END );
        REQUIRE_EQUAL( fileReader->tell(), tmpFileContents.size() - 10 );

        const auto nBytesRead = fileReader->read( readData.data(), readData.size() );
        REQUIRE_EQUAL( nBytesRead, std::min( tmpFileContents.size(), readData.size() ) );
        REQUIRE( std::equal( tmpFileContents.end() - 10, tmpFileContents.end() - 10 + 1, readData.begin() ) );
        REQUIRE_EQUAL( fileReader->tell(), tmpFileContents.size() - 9 );
    }
    {
        readData.assign( 1, '\0' );
        const auto nBytesRead = fileReader->read( readData.data(), readData.size() );
        REQUIRE_EQUAL( nBytesRead, std::min( tmpFileContents.size(), readData.size() ) );
        REQUIRE( std::equal( tmpFileContents.end() - 9, tmpFileContents.end() - 9 + 1, readData.begin() ) );
        REQUIRE_EQUAL( fileReader->tell(), tmpFileContents.size() - 8 );
    }

    /* Read multiple from middle. */
    {
        REQUIRE_EQUAL( fileReader->tell(), tmpFileContents.size() - 8 );
        fileReader->seek( -10, SEEK_CUR );
        REQUIRE_EQUAL( fileReader->tell(), tmpFileContents.size() - 18 );

        readData.assign( 5, '\0' );
        const auto nBytesRead = fileReader->read( readData.data(), readData.size() );
        REQUIRE_EQUAL( nBytesRead, std::min( tmpFileContents.size(), readData.size() ) );
        REQUIRE( std::equal( tmpFileContents.end() - 18, tmpFileContents.end() - 18 + 5, readData.begin() ) );
    }
}


void
testBufferedFileReaderSeek( const std::string& tmpFileName )
{
    constexpr size_t FILE_SIZE = 512_Ki;
    constexpr size_t BUFFER_SIZE = 64_Ki;

    std::vector<char> fileContents( FILE_SIZE );
    for ( size_t i = 0; i < fileContents.size(); ++i ) {
        fileContents[i] = static_cast<char>( i % 251 );
    }
    {
        std::ofstream outFile( tmpFileName, std::ios_base::out | std::ios_base::binary );
        outFile.write( fileContents.data(), static_cast<std::streamsize>( fileContents.size() ) );
    }

    BufferedFileReader fileReader( std::make_unique<StandardFileReader>( tmpFileName ), BUFFER_SIZE );

    const auto requireContentsAtCurrentPosition =
        [&] ( const size_t size )
        {
            const auto position = fileReader.tell();
            REQUIRE( position + size <= fileContents.size() );
            if ( position + size > fileContents.size() ) {
                return;
            }
            std::vector<char> readData( size );
            REQUIRE_EQUAL( fileReader.read( readData.data(), readData.size() ), size );
            REQUIRE( std::equal( readData.begin(), readData.end(),
                                 fileContents.begin() + static_cast<std::ptrdiff_t>( position ) ) );
        };

    /* Read past the first buffer so that the buffer start offset is not zero anymore. */
    for ( size_t i = 0; i < 200; ++i ) {
        requireContentsAtCurrentPosition( 1_Ki );
    }
    REQUIRE_EQUAL( fileReader.tell(), 200_Ki );
    REQUIRE( fileReader.tell() > BUFFER_SIZE );

    /* Seek to an absolute offset that is smaller than the buffer size and smaller than the buffer start offset. */
    fileReader.seekTo( 1000 );
    /* Previously, got: 197608 != 1000, and all tests below also returned wrong offsets! */
    REQUIRE_EQUAL( fileReader.tell(), size_t( 1000 ) );
    requireContentsAtCurrentPosition( 100 );

    /* Seek to an absolute offset larger than the buffer size but smaller than the buffer start offset. */
    fileReader.seekTo( 100_Ki );
    REQUIRE_EQUAL( fileReader.tell(), 100_Ki );
    requireContentsAtCurrentPosition( 100 );

    /* Seek forward to an offset outside of the current buffer. */
    fileReader.seek( 300_Ki, SEEK_SET );
    REQUIRE_EQUAL( fileReader.tell(), 300_Ki );
    requireContentsAtCurrentPosition( 100 );

    /* Seek relative to the end. */
    fileReader.seek( -10, SEEK_END );
    REQUIRE_EQUAL( fileReader.tell(), FILE_SIZE - 10 );
    requireContentsAtCurrentPosition( 10 );

    /* A read large enough to bypass the buffer must not desynchronize the buffer start offset from its contents. */
    fileReader.seekTo( 200_Ki );
    requireContentsAtCurrentPosition( 1 );
    requireContentsAtCurrentPosition( 300_Ki );
    REQUIRE_EQUAL( fileReader.tell(), 500_Ki + 1 );
    fileReader.seekTo( 500_Ki );
    REQUIRE_EQUAL( fileReader.tell(), 500_Ki );
    requireContentsAtCurrentPosition( 100 );
}


struct FileReaderOperation
{
    enum class Type
    {
        READ,
        SEEK,
    };

    Type type{ Type::READ };
    size_t readSize{ 0 };
    bool skip{ false };
    long long int seekOffset{ 0 };
    int seekOrigin{ SEEK_SET };
};


void
applyOperation( FileReader&                first,
                FileReader&                second,
                const FileReaderOperation& operation )
{
    switch ( operation.type )
    {
    case FileReaderOperation::Type::READ:
    {
        std::vector<char> firstData( operation.readSize );
        std::vector<char> secondData( operation.readSize );
        const auto firstBytesRead = first.read( operation.skip ? nullptr : firstData.data(), operation.readSize );
        const auto secondBytesRead = second.read( operation.skip ? nullptr : secondData.data(), operation.readSize );
        REQUIRE_EQUAL( firstBytesRead, secondBytesRead );
        if ( !operation.skip ) {
            REQUIRE( firstData == secondData );
        }
        break;
    }
    case FileReaderOperation::Type::SEEK:
    {
        const auto firstPosition = first.seek( operation.seekOffset, operation.seekOrigin );
        const auto secondPosition = second.seek( operation.seekOffset, operation.seekOrigin );
        REQUIRE_EQUAL( firstPosition, secondPosition );
        break;
    }
    }

    REQUIRE_EQUAL( first.tell(), second.tell() );
    REQUIRE_EQUAL( first.eof(), second.eof() );
}


void
testBufferedFileReaderRetainsCache( const std::string& tmpFileName )
{
    constexpr size_t FILE_SIZE = 512_Ki;
    constexpr size_t BUFFER_SIZE = 64_Ki;

    std::vector<char> fileContents( FILE_SIZE );
    for ( size_t i = 0; i < fileContents.size(); ++i ) {
        fileContents[i] = static_cast<char>( i % 251 );
    }
    {
        std::ofstream outFile( tmpFileName, std::ios_base::out | std::ios_base::binary );
        outFile.write( fileContents.data(), static_cast<std::streamsize>( fileContents.size() ) );
    }

    BufferedFileReader bufferedReader( std::make_unique<StandardFileReader>( tmpFileName ), BUFFER_SIZE );
    StandardFileReader reference( tmpFileName );

    /* Advance to 150 KiB so that the active cache window starts at 128 KiB. */
    for ( size_t i = 0; i < 150; ++i ) {
        applyOperation( bufferedReader, reference, { FileReaderOperation::Type::READ, 1_Ki, false, 0, SEEK_SET } );
    }
    REQUIRE_EQUAL( bufferedReader.tell(), 150_Ki );

    /* The first 42 KiB of this read come from the cache and the remainder bypasses it. */
    applyOperation( bufferedReader, reference, { FileReaderOperation::Type::READ, 200_Ki, false, 0, SEEK_SET } );
    REQUIRE_EQUAL( bufferedReader.tell(), 350_Ki );

    /* Seek back into the retained [128 KiB, 192 KiB) range and read from it. */
    applyOperation( bufferedReader, reference, { FileReaderOperation::Type::SEEK, 0, false, 150_Ki, SEEK_SET } );
    applyOperation( bufferedReader, reference, { FileReaderOperation::Type::READ, 1_Ki, false, 0, SEEK_SET } );

    /* Seek to the retained range's end. Reading there refills and repositions the underlying file. */
    applyOperation( bufferedReader, reference, { FileReaderOperation::Type::SEEK, 0, false, 192_Ki, SEEK_SET } );
    applyOperation( bufferedReader, reference, { FileReaderOperation::Type::READ, 1_Ki, false, 0, SEEK_SET } );

    /* Seek before, and then after, the newly active cache window. */
    applyOperation( bufferedReader, reference, { FileReaderOperation::Type::SEEK, 0, false, 100_Ki, SEEK_SET } );
    applyOperation( bufferedReader, reference, { FileReaderOperation::Type::READ, 1_Ki, false, 0, SEEK_SET } );
    applyOperation( bufferedReader, reference, { FileReaderOperation::Type::SEEK, 0, false, 300_Ki, SEEK_SET } );
    applyOperation( bufferedReader, reference, { FileReaderOperation::Type::READ, 1_Ki, false, 0, SEEK_SET } );

    applyOperation( bufferedReader, reference, { FileReaderOperation::Type::SEEK, 0, false, -10, SEEK_END } );
    applyOperation( bufferedReader, reference, { FileReaderOperation::Type::READ, 10, false, 0, SEEK_SET } );
}


void
testBufferedFileReaderDifferential( const std::string& tmpFileName )
{
    constexpr size_t FILE_SIZE = 256_Ki;
    constexpr size_t BUFFER_SIZE = 4_Ki;

    std::vector<std::byte> fileContents( FILE_SIZE );
    for ( size_t i = 0; i < fileContents.size(); ++i ) {
        fileContents[i] = static_cast<std::byte>( static_cast<char>( ( i * 17 + i / 251 ) % 251 ) );
    }
    {
        std::ofstream outFile( tmpFileName, std::ios_base::out | std::ios_base::binary );
        outFile.write( reinterpret_cast<const char*>( fileContents.data() ),
                       static_cast<std::streamsize>( fileContents.size() ) );
    }

    const std::vector<size_t> readSizes = {
        0, 1, 17, 255, BUFFER_SIZE - 1, BUFFER_SIZE, BUFFER_SIZE + 1, 2 * BUFFER_SIZE, 3 * BUFFER_SIZE + 17
    };

    std::vector<FileReaderOperation> operations;
    operations.emplace_back( FileReaderOperation{ .type = FileReaderOperation::Type::SEEK, .seekOffset = 0,
                                                  .seekOrigin = SEEK_SET } );

    /* Explicitly cover every read size with and without a destination buffer. */
    for ( const auto readSize : readSizes ) {
        operations.emplace_back( FileReaderOperation{ .type = FileReaderOperation::Type::READ, .readSize = readSize,
                                                      .skip = false, .seekOrigin = SEEK_SET } );
        operations.emplace_back( FileReaderOperation{ .type = FileReaderOperation::Type::READ, .readSize = readSize,
                                                      .skip = true, .seekOrigin = SEEK_SET } );
    }
    operations.emplace_back( FileReaderOperation{ .type = FileReaderOperation::Type::SEEK, .seekOffset = 0,
                                                  .seekOrigin = SEEK_SET } );

    std::mt19937_64 randomEngine{ 12345 };
    std::uniform_int_distribution<int> operationDistribution( 0, 99 );
    std::uniform_int_distribution<size_t> readSizeDistribution( 0, readSizes.size() - 1 );
    std::uniform_int_distribution<int> skipDistribution( 0, 3 );
    std::uniform_int_distribution<long long int> targetPositionDistribution(
        0, static_cast<long long int>( FILE_SIZE ) );
    std::uniform_int_distribution<int> seekOriginDistribution( 0, 2 );
    const int seekOrigins[] = { SEEK_SET, SEEK_CUR, SEEK_END };

    /* Generate only seeks that both readers accept. StandardFileReader rejects relative seeks before the start
     * and does not clamp absolute seeks, while BufferedFileReader clamps with effectiveOffset. */
    long long int position = 0;
    constexpr size_t N_OPERATIONS = 2000;
    for ( size_t i = 0; i < N_OPERATIONS; ++i ) {
        if ( operationDistribution( randomEngine ) < 60 ) {
            const auto readSize = readSizes[readSizeDistribution( randomEngine )];
            const auto skip = skipDistribution( randomEngine ) == 0;
            operations.emplace_back( FileReaderOperation{ .type = FileReaderOperation::Type::READ, .readSize = readSize,
                                                          .skip = skip,
                                                          .seekOrigin = SEEK_SET } );
            position += static_cast<long long int>( std::min( readSize, FILE_SIZE - static_cast<size_t>( position ) ) );
        } else {
            const auto target = targetPositionDistribution( randomEngine );
            const auto origin = seekOrigins[seekOriginDistribution( randomEngine )];
            long long int offset = target;
            if ( origin == SEEK_CUR ) {
                offset = target - position;
            } else if ( origin == SEEK_END ) {
                offset = target - static_cast<long long int>( FILE_SIZE );
            }
            operations.emplace_back( FileReaderOperation{ .type = FileReaderOperation::Type::SEEK, .seekOffset = offset,
                                                          .seekOrigin = origin } );
            position = target;
        }
    }

    {
        BufferedFileReader bufferedReader( std::make_unique<StandardFileReader>( tmpFileName ), BUFFER_SIZE );
        StandardFileReader reference( tmpFileName );
        for ( const auto& operation : operations ) {
            applyOperation( bufferedReader, reference, operation );
        }
    }

    {
        BufferedFileReader bufferedReader( fileContents, BUFFER_SIZE );
        BufferViewFileReader reference( fileContents );
        for ( const auto& operation : operations ) {
            applyOperation( bufferedReader, reference, operation );
        }
    }
}


void
testNullBufferSkipAtEnd( FileReader&              fileReader,
                         const std::vector<char>& fileContents )
{
    REQUIRE_EQUAL( fileReader.tell(), size_t( 0 ) );

    std::vector<char> firstBytes( 100 );
    REQUIRE_EQUAL( fileReader.read( firstBytes.data(), firstBytes.size() ), firstBytes.size() );
    REQUIRE( std::equal( firstBytes.begin(), firstBytes.end(), fileContents.begin() ) );

    /* A zero-length null read must not change the position. */
    REQUIRE_EQUAL( fileReader.read( nullptr, 0 ), size_t( 0 ) );
    REQUIRE_EQUAL( fileReader.tell(), firstBytes.size() );

    /* Skipping past the end returns only the bytes that are still available. */
    REQUIRE_EQUAL( fileReader.read( nullptr, fileContents.size() ), fileContents.size() - firstBytes.size() );
    REQUIRE_EQUAL( fileReader.tell(), fileContents.size() );
    REQUIRE( fileReader.eof() );

    REQUIRE_EQUAL( fileReader.read( nullptr, 0 ), size_t( 0 ) );
    REQUIRE_EQUAL( fileReader.read( nullptr, 100 ), size_t( 0 ) );
    REQUIRE_EQUAL( fileReader.tell(), fileContents.size() );
}


void
testStandardFileReaderNullBufferBeyondEnd( const std::string& tmpFileName,
                                           size_t             fileSize )
{
    StandardFileReader fileReader( tmpFileName );

    /* Seeking beyond the end is allowed, but a skip may only report and advance over available bytes. */
    const auto beyondEndOffset = 2 * fileSize;
    REQUIRE_EQUAL( fileReader.seek( static_cast<long long int>( beyondEndOffset ) ), beyondEndOffset );
    REQUIRE_EQUAL( fileReader.read( nullptr, 100 ), size_t( 0 ) );
    REQUIRE_EQUAL( fileReader.tell(), beyondEndOffset );

    /* A non-null read behaves the same way, so the two forms must not disagree. */
    char byte{ 0 };
    REQUIRE_EQUAL( fileReader.read( &byte, 1 ), size_t( 0 ) );
    REQUIRE_EQUAL( fileReader.tell(), beyondEndOffset );
}


void
testStandardFileReaderOffsetsBeyond32Bit( const std::string& tmpFileName )
{
    StandardFileReader fileReader( tmpFileName );
    constexpr long long int offset = 3LL * 1024 * 1024 * 1024;
    REQUIRE_EQUAL( fileReader.seek( offset, SEEK_SET ), static_cast<uintmax_t>( offset ) );
    REQUIRE_EQUAL( fileReader.tell(), static_cast<uintmax_t>( offset ) );
    REQUIRE_EQUAL( fileReader.seek( 0, SEEK_SET ), uintmax_t{ 0 } );
}


#if !defined(_WIN32)
void
testMakeUniqueFilePtrClosesDescriptorOnFdopenFailure()
{
    int fileDescriptors[2] = { -1, -1 };
    REQUIRE_EQUAL( ::pipe( fileDescriptors ), 0 );
    const auto duplicatedFd = ::dup( fileDescriptors[0] );
    REQUIRE( duplicatedFd >= 0 );

    /* An invalid mode makes fdopen fail before it takes ownership. The transferred descriptor must not leak. */
    REQUIRE( make_unique_file_ptr( duplicatedFd, "invalid-mode" ) == nullptr );
    REQUIRE_EQUAL( ::fcntl( duplicatedFd, F_GETFD ), -1 );
    REQUIRE_EQUAL( errno, EBADF );

    REQUIRE_EQUAL( ::close( fileDescriptors[0] ), 0 );
    REQUIRE_EQUAL( ::close( fileDescriptors[1] ), 0 );
}


void
testStandardFileReaderNullBufferOnPipe()
{
    std::vector<char> fileContents( 100 );
    for ( size_t i = 0; i < fileContents.size(); ++i ) {
        fileContents[i] = static_cast<char>( i % 251 );
    }

    int fileDescriptors[2] = { -1, -1 };
    REQUIRE_EQUAL( ::pipe( fileDescriptors ), 0 );
    REQUIRE_EQUAL( ::write( fileDescriptors[1], fileContents.data(), fileContents.size() ),
                   static_cast<ssize_t>( fileContents.size() ) );
    REQUIRE_EQUAL( ::close( fileDescriptors[1] ), 0 );

    StandardFileReader fileReader( fileDescriptors[0] );
    REQUIRE( !fileReader.seekable() );
    /* A pipe reports st_size == 0, which must not be mistaken for a real file size. */
    REQUIRE( !fileReader.size().has_value() );

    /* A skip must not consume or report more than requested even if the pipe contains more data. */
    REQUIRE_EQUAL( fileReader.read( nullptr, 1 ), size_t( 1 ) );
    REQUIRE_EQUAL( fileReader.tell(), size_t( 1 ) );
    REQUIRE( !fileReader.eof() );

    REQUIRE_EQUAL( fileReader.read( nullptr, fileContents.size() ), fileContents.size() - 1 );
    REQUIRE_EQUAL( fileReader.tell(), fileContents.size() );
    REQUIRE( fileReader.eof() );

    REQUIRE_EQUAL( fileReader.read( nullptr, 100 ), size_t( 0 ) );

    REQUIRE_EQUAL( ::close( fileDescriptors[0] ), 0 );
}


void
testNonRegularFileHasUnknownSize()
{
    StandardFileReader reader( "/dev/null" );
    REQUIRE( !reader.seekable() );
    REQUIRE( !reader.size().has_value() );

    char byte{ 0 };
    REQUIRE_EQUAL( reader.read( &byte, 1 ), size_t( 0 ) );
    REQUIRE( reader.eof() );
}


void
testBufferedFileReaderRetainsCacheOnPipe()
{
    constexpr size_t FILE_SIZE = 20_Ki;
    constexpr size_t BUFFER_SIZE = 4_Ki;

    std::vector<char> fileContents( FILE_SIZE );
    for ( size_t i = 0; i < fileContents.size(); ++i ) {
        fileContents[i] = static_cast<char>( ( i * 13 + i / 251 ) % 251 );
    }

    int fileDescriptors[2] = { -1, -1 };
    REQUIRE_EQUAL( ::pipe( fileDescriptors ), 0 );
    REQUIRE_EQUAL( ::write( fileDescriptors[1], fileContents.data(), fileContents.size() ),
                   static_cast<ssize_t>( fileContents.size() ) );
    REQUIRE_EQUAL( ::close( fileDescriptors[1] ), 0 );

    BufferedFileReader reader( std::make_unique<StandardFileReader>( fileDescriptors[0] ), BUFFER_SIZE );
    REQUIRE( !reader.seekable() );
    REQUIRE( !reader.size().has_value() );

    std::vector<char> firstBytes( 1_Ki );
    REQUIRE_EQUAL( reader.read( firstBytes.data(), firstBytes.size() ), firstBytes.size() );
    REQUIRE( std::equal( firstBytes.begin(), firstBytes.end(), fileContents.begin() ) );

    /* This read consumes the rest of the cache and then bypasses it with a direct read. The cache is retained. */
    std::vector<char> directBytes( 8_Ki );
    REQUIRE_EQUAL( reader.read( directBytes.data(), directBytes.size() ), directBytes.size() );
    REQUIRE( std::equal( directBytes.begin(), directBytes.end(),
                         fileContents.begin() + static_cast<std::ptrdiff_t>( firstBytes.size() ) ) );

    /* Seek back into the retained [0, 4 KiB) range. A non-seekable reader can serve this without touching the file. */
    REQUIRE_EQUAL( reader.seek( 2_Ki, SEEK_SET ), 2_Ki );
    std::vector<char> cachedBytes( 2_Ki );
    REQUIRE_EQUAL( reader.read( cachedBytes.data(), cachedBytes.size() ), cachedBytes.size() );
    REQUIRE( std::equal( cachedBytes.begin(), cachedBytes.end(),
                         fileContents.begin() + static_cast<std::ptrdiff_t>( 2_Ki ) ) );

    REQUIRE_EQUAL( ::close( fileDescriptors[0] ), 0 );
}
#endif


void
testBufferViewFileReaderNullBuffer()
{
    std::vector<char> fileContents( 512_Ki );
    for ( size_t i = 0; i < fileContents.size(); ++i ) {
        fileContents[i] = static_cast<char>( i % 251 );
    }

    BufferViewFileReader fileReader( fileContents );

    std::vector<char> firstBytes( 1000 );
    REQUIRE_EQUAL( fileReader.read( firstBytes.data(), firstBytes.size() ), firstBytes.size() );
    REQUIRE( std::equal( firstBytes.begin(), firstBytes.end(), fileContents.begin() ) );

    /* A null destination means skipping bytes and must not be passed to memcpy. */
    const size_t skipSize = 5000;
    REQUIRE_EQUAL( fileReader.read( nullptr, skipSize ), skipSize );
    REQUIRE_EQUAL( fileReader.tell(), firstBytes.size() + skipSize );

    const auto position = fileReader.tell();
    std::vector<char> readData( 100 );
    REQUIRE_EQUAL( fileReader.read( readData.data(), readData.size() ), readData.size() );
    REQUIRE( std::equal( readData.begin(), readData.end(),
                         fileContents.begin() + static_cast<std::ptrdiff_t>( position ) ) );
}


void
testBufferedFileReaderNullBuffer( const std::string& tmpFileName )
{
    constexpr size_t FILE_SIZE = 512_Ki;
    constexpr size_t BUFFER_SIZE = 64_Ki;

    std::vector<char> fileContents( FILE_SIZE );
    for ( size_t i = 0; i < fileContents.size(); ++i ) {
        fileContents[i] = static_cast<char>( i % 251 );
    }
    {
        std::ofstream outFile( tmpFileName, std::ios_base::out | std::ios_base::binary );
        outFile.write( fileContents.data(), static_cast<std::streamsize>( fileContents.size() ) );
    }

    BufferedFileReader fileReader( std::make_unique<StandardFileReader>( tmpFileName ), BUFFER_SIZE );

    /* Partially consume the internal buffer so that a subsequent skip has to read from the file. */
    std::vector<char> firstBytes( 1000 );
    REQUIRE_EQUAL( fileReader.read( firstBytes.data(), firstBytes.size() ), firstBytes.size() );
    REQUIRE_EQUAL( fileReader.tell(), firstBytes.size() );

    /* A null destination means skipping bytes. The remaining buffered bytes are fewer than the requested amount,
     * so this takes the refill path, which must not derive a destination pointer from the null buffer. */
    const size_t skipSize = BUFFER_SIZE - firstBytes.size() + 10;
    REQUIRE_EQUAL( fileReader.read( nullptr, skipSize ), skipSize );
    REQUIRE_EQUAL( fileReader.tell(), firstBytes.size() + skipSize );

    /* Also exercise the direct path for reads larger than the buffer. */
    const size_t largeSkip = 2 * BUFFER_SIZE;
    REQUIRE_EQUAL( fileReader.read( nullptr, largeSkip ), largeSkip );
    REQUIRE_EQUAL( fileReader.tell(), firstBytes.size() + skipSize + largeSkip );

    /* The skip must not have changed where the following read takes its data from. */
    const auto position = fileReader.tell();
    std::vector<char> readData( 100 );
    REQUIRE_EQUAL( fileReader.read( readData.data(), readData.size() ), readData.size() );
    REQUIRE( std::equal( readData.begin(), readData.end(),
                         fileContents.begin() + static_cast<std::ptrdiff_t>( position ) ) );
}


void
testBufferViewFileReaderRejectsSeeksOutsideRange()
{
    const std::vector<char> contents( 100, 'x' );
    BufferViewFileReader reader( contents );

    REQUIRE_EQUAL( reader.seek( contents.size(), SEEK_SET ), contents.size() );

    bool threwPastEnd{ false };
    try {
        (void)reader.seek( static_cast<long long int>( contents.size() ) + 1, SEEK_SET );
    } catch ( const std::invalid_argument& ) {
        threwPastEnd = true;
    }
    REQUIRE( threwPastEnd );

    bool threwNegative{ false };
    try {
        (void)reader.seek( -1, SEEK_SET );
    } catch ( const std::invalid_argument& ) {
        threwNegative = true;
    }
    REQUIRE( threwNegative );
}


void
testEmptyInMemoryBufferedFileReaderIsNotClosed()
{
    BufferedFileReader reader{ BufferedFileReader::AlignedBuffer{} };
    REQUIRE( !reader.closed() );
    REQUIRE( reader.eof() );
    char byte{ 0 };
    REQUIRE_EQUAL( reader.read( &byte, 1 ), 0U );
}


void
testSinglePassReaderPropagatesReadFailure()
{
    SinglePassFileReader reader( std::make_unique<NonSeekableFileReader>( 100 ) );
    std::array<char, 16> buffer{};

    bool threw{ false };
    try {
        while ( reader.read( buffer.data(), buffer.size() ) > 0 ) {}
    } catch ( const std::runtime_error& exception ) {
        threw = std::string( exception.what() ).find( "Simulated read failure" ) != std::string::npos;
    }
    REQUIRE( threw );
}


void
testSinglePassReaderFailFlagIsError()
{
    SinglePassFileReader reader( std::make_unique<FailingReadFileReader>() );
    std::array<char, 16> buffer{};

    bool threw{ false };
    try {
        while ( reader.read( buffer.data(), buffer.size() ) > 0 ) {}
    } catch ( const std::runtime_error& exception ) {
        threw = std::string( exception.what() ).find( "Failed to read" ) != std::string::npos;
    }
    REQUIRE( threw );
}


void
testStandardFileReaderFreadError()
{
#if defined(__linux__)
    auto directory = createTemporaryDirectory( "testFileReader-directory" );
    const auto directoryPath = directory.path().string();

    /* Reading from a directory makes fread set ferror without returning data. */
    {
        StandardFileReader reader( directoryPath );
        char byte{ 0 };
        bool threw{ false };
        try {
            (void)reader.read( &byte, 1 );
        } catch ( const std::runtime_error& exception ) {
            threw = std::string( exception.what() ).find( "Failed to read" ) != std::string::npos;
        }
        REQUIRE( threw );
        REQUIRE( reader.fail() );
    }

    /* The skip path must report the error as well. */
    {
        StandardFileReader reader( directoryPath );
        bool threw{ false };
        try {
            (void)reader.read( nullptr, 1 );
        } catch ( const std::runtime_error& exception ) {
            threw = std::string( exception.what() ).find( "Failed to read" ) != std::string::npos;
        }
        REQUIRE( threw );
    }
#endif
}


void
testSinglePassReaderFailureIsNotEof()
{
    auto reader = std::make_unique<SinglePassFileReader>( std::make_unique<NonSeekableFileReader>( 100 ) );
    BitStringFinder<48> finder( std::move( reader ), 0x314159265359ULL, /* fileBufferSizeBytes */ 4_Ki );

    bool threw{ false };
    try {
        while ( finder.find() != std::numeric_limits<size_t>::max() ) {}
    } catch ( const std::runtime_error& exception ) {
        threw = std::string( exception.what() ).find( "Simulated read failure" ) != std::string::npos;
    }
    REQUIRE( threw );
}


void
testSinglePassReaderReadAtOrPastEnd()
{
    const std::vector<char> fileContents( 100, 'x' );

    /* A read starting past the end of a stream with unknown size must return 0 like StandardFileReader
     * instead of throwing an internal error. Block the reader thread before EOF so that the seek does not
     * race with size() becoming known and clamping the offset. */
    {
        auto underlyingFile = std::make_unique<BlockingFileReader>( fileContents );
        auto* const underlyingFileRaw = underlyingFile.get();
        SinglePassFileReader reader( std::move( underlyingFile ) );
        const auto pastEnd = 2 * fileContents.size();
        underlyingFileRaw->waitForReadToStart();
        REQUIRE_EQUAL( reader.seek( static_cast<long long int>( pastEnd ), SEEK_SET ), pastEnd );
        underlyingFileRaw->returnFromRead();
        char byte{ 'y' };
        REQUIRE_EQUAL( reader.read( &byte, 1 ), size_t( 0 ) );
        REQUIRE_EQUAL( byte, 'y' );
        REQUIRE_EQUAL( reader.tell(), pastEnd );
        REQUIRE( reader.eof() );
    }

    /* A read starting at EOF returns 0 and must not touch the caller buffer. */
    {
        SinglePassFileReader reader( std::make_unique<NonSeekableFileReader>( fileContents ) );
        char byte{ 'y' };
        REQUIRE_EQUAL( reader.read( nullptr, fileContents.size() ), fileContents.size() );
        REQUIRE( reader.eof() );
        REQUIRE_EQUAL( reader.read( &byte, 1 ), size_t( 0 ) );
        REQUIRE_EQUAL( byte, 'y' );
        REQUIRE_EQUAL( reader.tell(), fileContents.size() );
    }
}


void
testSinglePassReaderSeekEnd()
{
    std::vector<char> fileContents( 4000 );
    for ( size_t i = 0; i < fileContents.size(); ++i ) {
        fileContents[i] = static_cast<char>( 'a' + ( i % 26 ) );
    }
    SinglePassFileReader reader( std::make_unique<NonSeekableFileReader>( fileContents ) );

    REQUIRE_EQUAL( reader.seek( 0, SEEK_END ), static_cast<uintmax_t>( fileContents.size() ) );
    REQUIRE_EQUAL( reader.tell(), static_cast<uintmax_t>( fileContents.size() ) );
    REQUIRE( reader.eof() );
    REQUIRE( reader.size().has_value() );
    REQUIRE_EQUAL( *reader.size(), static_cast<uintmax_t>( fileContents.size() ) );

    REQUIRE_EQUAL( reader.seek( -10, SEEK_END ), static_cast<uintmax_t>( fileContents.size() - 10 ) );
    char buffer[10]{};
    REQUIRE_EQUAL( reader.read( buffer, sizeof( buffer ) ), sizeof( buffer ) );
    REQUIRE( std::equal( buffer, buffer + sizeof( buffer ),
                         fileContents.end() - static_cast<std::ptrdiff_t>( sizeof( buffer ) ) ) );
}


void
testSinglePassReaderRejectsReadAndSeekAfterClose()
{
    SinglePassFileReader reader( std::make_unique<NonSeekableFileReader>( std::vector<char>( 100, 'x' ) ) );
    char byte{ 'y' };
    /* Drain to EOF first so that a read after close fails fast instead of blocking on the stopped reader thread. */
    REQUIRE_EQUAL( reader.read( nullptr, 100 ), size_t( 100 ) );
    REQUIRE( reader.eof() );

    reader.close();
    REQUIRE( reader.closed() );

    const auto throwsReaderClosed =
        [&] ( const auto& operation )
        {
            try {
                operation();
            } catch ( const ReaderClosed& ) {
                return true;
            } catch ( ... ) {}
            return false;
        };

    REQUIRE( throwsReaderClosed( [&] () { (void)reader.read( &byte, 1 ); } ) );
    REQUIRE( throwsReaderClosed( [&] () { (void)reader.seek( 0, SEEK_SET ); } ) );
}


void
testSinglePassReaderCloseWakesBlockedRead()
{
    auto blockingFile = std::make_unique<BlockingFileReader>();
    auto* const blockingFileRaw = blockingFile.get();
    SinglePassFileReader reader( std::move( blockingFile ) );

    std::mutex readReturnMutex;
    std::condition_variable readReturnCondition;
    bool readReturned{ false };
    std::thread readThread(
        [&] () {
            try {
                char byte{ 0 };
                (void)reader.read( &byte, 4 * SinglePassFileReader::CHUNK_SIZE );
            } catch ( ... ) {}
            {
                const std::lock_guard lock( readReturnMutex );
                readReturned = true;
            }
            readReturnCondition.notify_all();
        } );

    /* The consumer is now waiting in bufferUpTo() while the reader thread is blocked in the underlying read. */
    blockingFileRaw->waitForReadToStart();

    std::thread closeThread( [&] () { reader.close(); } );

    bool returnedBeforeRelease{ false };
    {
        std::unique_lock lock( readReturnMutex );
        returnedBeforeRelease =
            readReturnCondition.wait_for( lock, std::chrono::seconds( 5 ), [&] () { return readReturned; } );
    }

    /* Let the underlying read return so that close() can join the reader thread even when the notification
     * above did not wake the consumer. */
    blockingFileRaw->returnFromRead();
    closeThread.join();
    readThread.join();

    REQUIRE( returnedBeforeRelease );
}


void
testSharedFileReaderTakesOwnership()
{
    /* Constructing from another SharedFileReader must delete the wrapper that it was given. */
    {
        gnCountingFileReaderDestructions = 0;
        {
            auto first = std::make_unique<SharedFileReader>(
                std::make_unique<CountingFileReader>( /* seekable */ true ) );
            auto second = std::make_unique<SharedFileReader>( std::move( first ) );
            REQUIRE( first == nullptr );
            REQUIRE( second != nullptr );
            REQUIRE_EQUAL( gnCountingFileReaderDestructions, 0 );
        }
        /* A leaked wrapper would keep its reference on the underlying reader and prevent its destruction. */
        REQUIRE_EQUAL( gnCountingFileReaderDestructions, 1 );
    }

    /* A non-seekable reader that is rejected must still be released because ownership was transferred. */
    {
        gnCountingFileReaderDestructions = 0;
        auto nonSeekable = std::make_unique<CountingFileReader>( /* seekable */ false );
        bool threw = false;
        try {
            const SharedFileReader reader( std::move( nonSeekable ) );
            (void)reader;
        } catch ( const std::invalid_argument& ) {
            threw = true;
        }
        REQUIRE( threw );
        REQUIRE( nonSeekable == nullptr );
        REQUIRE_EQUAL( gnCountingFileReaderDestructions, 1 );
    }
}


void
testSharedFileReaderReleasesOnThrowingMemberInit()
{
    /* A throwing size() is evaluated in the member initializer list. The transferred reader must already be owned
     * by the constructor parameter so that it is released when the initializer throws. */
    gnCountingFileReaderDestructions = 0;
    auto file = std::make_unique<CountingFileReader>( /* seekable */ true, /* throwOnSize */ true );
    bool threw = false;
    try {
        const SharedFileReader reader( std::move( file ) );
        (void)reader;
    } catch ( const std::runtime_error& ) {
        threw = true;
    }
    REQUIRE( threw );
    REQUIRE( file == nullptr );
    REQUIRE_EQUAL( gnCountingFileReaderDestructions, 1 );
}


void
testSharedFileReaderCloneAndClose( const std::string& fileName )
{
    auto reader = std::make_unique<SharedFileReader>( std::make_unique<StandardFileReader>( fileName ) );

    reader->setUsePread( false );
    const auto clone = reader->clone();
    auto* const sharedClone = dynamic_cast<SharedFileReader*>( clone.get() );
    REQUIRE( sharedClone != nullptr );
    REQUIRE( !sharedClone->usePread() );

    reader->close();
    REQUIRE( reader->closed() );

    bool filenoThrew{ false };
    try {
        static_cast<void>( reader->fileno() );
    } catch ( const std::invalid_argument& ) {
        filenoThrew = true;
    }
    REQUIRE( filenoThrew );

    bool seekThrew{ false };
    try {
        static_cast<void>( reader->seek( 0, SEEK_END ) );
    } catch ( const std::invalid_argument& ) {
        seekThrew = true;
    }
    REQUIRE( seekThrew );
}


void
testPwriteAllToFdRejectsOverflow( const std::string& tmpFileName )
{
#ifdef HAVE_IOVEC
    const auto path = tmpFileName + "-pwrite.tmp";
    const auto fileDescriptor = ::open( path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600 );
    REQUIRE( fileDescriptor >= 0 );

    bool offsetThrew{ false };
    try {
        pwriteAllToFd( fileDescriptor, "x", 1, std::numeric_limits<uint64_t>::max() );
    } catch ( const std::overflow_error& ) {
        offsetThrew = true;
    }
    REQUIRE( offsetThrew );

    const auto maximumOffset = static_cast<uint64_t>( std::numeric_limits<off_t>::max() );
    bool rangeThrew{ false };
    try {
        pwriteAllToFd( fileDescriptor, "xy", 2, maximumOffset );
    } catch ( const std::overflow_error& ) {
        rangeThrew = true;
    }
    REQUIRE( rangeThrew );

    pwriteAllToFd( fileDescriptor, "ok", 2, 0 );
    std::array<char, 2> contents{};
    REQUIRE_EQUAL( ::pread( fileDescriptor, contents.data(), contents.size(), 0 ), ssize_t( 2 ) );
    REQUIRE( ( contents == std::array<char, 2>{ 'o', 'k' } ) );
    REQUIRE_EQUAL( ::close( fileDescriptor ), 0 );
    std::remove( path.c_str() );
#endif
}


void
testResolveOffsetRejectsTargetsBeyondSignedRange()
{
    constexpr auto MAX_SIGNED = static_cast<uintmax_t>( std::numeric_limits<long long int>::max() );
    FixedSizeFileReader reader( MAX_SIGNED + 1U );
    REQUIRE_EQUAL( reader.seek( -1, SEEK_END ), MAX_SIGNED );
    REQUIRE_EQUAL( reader.seek( std::numeric_limits<long long int>::lowest(), SEEK_END ), uintmax_t{ 0 } );

    bool threw{ false };
    try {
        static_cast<void>( reader.seek( 0, SEEK_END ) );
    } catch ( const std::out_of_range& ) {
        threw = true;
    }
    REQUIRE( threw );
}


void
testEmbeddedNullPathIsRejected()
{
    const std::string pathWithNull = std::string( "prefix" ) + '\0' + "suffix";

    bool readerThrew{ false };
    try {
        StandardFileReader reader( pathWithNull );
    } catch ( const std::invalid_argument& ) {
        readerThrew = true;
    }
    REQUIRE( readerThrew );

    bool writerThrew{ false };
    try {
        OutputFile file( pathWithNull );
    } catch ( const std::invalid_argument& ) {
        writerThrew = true;
    }
    REQUIRE( writerThrew );
}


int
main()
{
    const std::string tmpFileName = "testFileReader-test-file.tmp";
    const auto tmpFileContents = fillFile( tmpFileName );
    std::cerr << "Written data: " << tmpFileContents << "\n";
    std::cerr << "Wrote " << tmpFileContents.size() << " B\n";

    testUniqueFilePointer( tmpFileName, tmpFileContents );

    const auto standardFileReader = std::make_unique<StandardFileReader>( tmpFileName );
    testFileReader( tmpFileContents, standardFileReader.get() );

    const auto bufferedFileReader =
        std::make_unique<BufferedFileReader>( std::make_unique<StandardFileReader>( tmpFileName ) );
    testFileReader( tmpFileContents, bufferedFileReader.get() );

    const auto memoryFileReader =
        std::make_unique<BufferedFileReader>( std::vector<char>( tmpFileContents.begin(), tmpFileContents.end() ) );
    testFileReader( tmpFileContents, memoryFileReader.get() );

    const auto bufferedSeekFileName = std::string( tmpFileName ) + "-buffered-seek.tmp";
    testBufferedFileReaderSeek( bufferedSeekFileName );
    std::remove( bufferedSeekFileName.c_str() );

    const auto bufferedCacheFileName = std::string( tmpFileName ) + "-buffered-cache.tmp";
    testBufferedFileReaderRetainsCache( bufferedCacheFileName );
    std::remove( bufferedCacheFileName.c_str() );

    const auto bufferedDifferentialFileName = std::string( tmpFileName ) + "-buffered-differential.tmp";
    testBufferedFileReaderDifferential( bufferedDifferentialFileName );
    std::remove( bufferedDifferentialFileName.c_str() );

    /* All readers must agree on the skip semantics, including zero-length and past-the-end skips. */
    const std::vector<char> contents( tmpFileContents.begin(), tmpFileContents.end() );
    {
        StandardFileReader standardReader( tmpFileName );
        testNullBufferSkipAtEnd( standardReader, contents );
    }
    {
        BufferedFileReader bufferedReader( std::make_unique<StandardFileReader>( tmpFileName ) );
        testNullBufferSkipAtEnd( bufferedReader, contents );
    }
    {
        BufferViewFileReader bufferViewReader( contents );
        testNullBufferSkipAtEnd( bufferViewReader, contents );
    }

    testStandardFileReaderNullBufferBeyondEnd( tmpFileName, tmpFileContents.size() );
    testStandardFileReaderFreadError();
    testStandardFileReaderOffsetsBeyond32Bit( tmpFileName );
    testResolveOffsetRejectsTargetsBeyondSignedRange();
    testPwriteAllToFdRejectsOverflow( tmpFileName );

#if !defined(_WIN32)
    testMakeUniqueFilePtrClosesDescriptorOnFdopenFailure();
    testStandardFileReaderNullBufferOnPipe();
    testNonRegularFileHasUnknownSize();
    testBufferedFileReaderRetainsCacheOnPipe();
#endif

    testSinglePassReaderPropagatesReadFailure();
    testSinglePassReaderFailFlagIsError();
    testSinglePassReaderFailureIsNotEof();
    testSinglePassReaderReadAtOrPastEnd();
    testSinglePassReaderSeekEnd();
    testSinglePassReaderRejectsReadAndSeekAfterClose();
    testSinglePassReaderCloseWakesBlockedRead();
    testSharedFileReaderTakesOwnership();
    testSharedFileReaderReleasesOnThrowingMemberInit();
    testSharedFileReaderCloneAndClose( tmpFileName );
    testBufferViewFileReaderNullBuffer();
    testBufferViewFileReaderRejectsSeeksOutsideRange();
    testEmptyInMemoryBufferedFileReaderIsNotClosed();
    testEmbeddedNullPathIsRejected();

    const auto bufferedNullFileName = std::string( tmpFileName ) + "-buffered-null.tmp";
    testBufferedFileReaderNullBuffer( bufferedNullFileName );
    std::remove( bufferedNullFileName.c_str() );

    std::cout << "Tests successful: " << ( gnTests - gnTestErrors ) << " / " << gnTests << "\n";

    return gnTestErrors == 0 ? 0 : 1;
}
