#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <thread>
#include <filesystem>
#include <mutex>
#include <optional>
#include <source_location>
#include <stdexcept>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <filereader/BufferView.hpp>
#include <filereader/FileReader.hpp>

#include "common.hpp"  // duration
#include "FileUtils.hpp"

#if !defined( _WIN32 )
    #include <fcntl.h>
    #include <unistd.h>
#endif

#ifdef __APPLE_CC__
    #include <AvailabilityMacros.h>
#endif


namespace rapidgzip
{
int gnTests = 0;  // NOLINT
int gnTestErrors = 0;  // NOLINT


#if !defined( _WIN32 )
class ScopedStandardOutputRedirect
{
public:
    explicit
    ScopedStandardOutputRedirect( const std::string& path )
    {
        m_oldFileDescriptor = ::dup( STDOUT_FILENO );
        const auto newFileDescriptor = ::open( path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644 );
        if ( ( m_oldFileDescriptor < 0 ) || ( newFileDescriptor < 0 )
             || ( ::dup2( newFileDescriptor, STDOUT_FILENO ) < 0 ) ) {
            if ( newFileDescriptor >= 0 ) {
                ::close( newFileDescriptor );
            }
            throw std::runtime_error( "Could not redirect stdout to '" + path + "'." );
        }
        ::close( newFileDescriptor );
    }

    ~ScopedStandardOutputRedirect()
    {
        if ( m_oldFileDescriptor >= 0 ) {
            ::dup2( m_oldFileDescriptor, STDOUT_FILENO );
            ::close( m_oldFileDescriptor );
        }
    }

    ScopedStandardOutputRedirect( const ScopedStandardOutputRedirect& ) = delete;
    ScopedStandardOutputRedirect& operator=( const ScopedStandardOutputRedirect& ) = delete;

private:
    int m_oldFileDescriptor{ -1 };
};


class ScopedStandardInputRedirect
{
public:
    explicit
    ScopedStandardInputRedirect( const std::string& path )
    {
        m_oldFileDescriptor = ::dup( STDIN_FILENO );
        const auto newFileDescriptor = ::open( path.c_str(), O_RDONLY );
        if ( ( m_oldFileDescriptor < 0 ) || ( newFileDescriptor < 0 )
             || ( ::dup2( newFileDescriptor, STDIN_FILENO ) < 0 ) ) {
            if ( newFileDescriptor >= 0 ) {
                ::close( newFileDescriptor );
            }
            throw std::runtime_error( "Could not redirect stdin from '" + path + "'." );
        }
        ::close( newFileDescriptor );
    }

    ~ScopedStandardInputRedirect()
    {
        if ( m_oldFileDescriptor >= 0 ) {
            ::dup2( m_oldFileDescriptor, STDIN_FILENO );
            ::close( m_oldFileDescriptor );
        }
    }

    ScopedStandardInputRedirect( const ScopedStandardInputRedirect& ) = delete;
    ScopedStandardInputRedirect& operator=( const ScopedStandardInputRedirect& ) = delete;

private:
    int m_oldFileDescriptor{ -1 };
};
#endif


/**
 * An in-memory, non-seekable file reader.
 *
 * The single-argument constructor creates a failure-injection reader that returns zero bytes and throws after the
 * given number of bytes. This is useful for testing exception propagation out of asynchronous readers.
 */
class NonSeekableFileReader final :
    public FileReader
{
public:
    explicit
    NonSeekableFileReader( std::vector<char>           data,
                           const std::optional<size_t> throwAfterBytes = std::nullopt ) :
        m_data( std::move( data ) ),
        m_throwAfterBytes( throwAfterBytes )
    {
        if ( m_throwAfterBytes && ( *m_throwAfterBytes > m_data.size() ) ) {
            throw std::invalid_argument( "The throw position must be within the reader data!" );
        }
    }

    explicit
    NonSeekableFileReader( const size_t throwAfterBytes ) :
        NonSeekableFileReader( std::vector<char>( throwAfterBytes, '\0' ), throwAfterBytes )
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

    /** EOF is only reported after a read past the end, like a socket or pipe that has not been probed yet. */
    [[nodiscard]] bool
    eof() const override
    {
        return m_eof;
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
    read( char* buffer, size_t nMaxBytesToRead ) override
    {
        if ( m_throwAfterBytes && ( m_position >= *m_throwAfterBytes ) ) {
            throw std::runtime_error( "Simulated read failure" );
        }
        if ( m_position >= m_data.size() ) {
            m_eof = true;
            return 0;
        }
        const auto nBytesRead = std::min( nMaxBytesToRead, m_data.size() - m_position );
        std::memcpy( buffer, m_data.data() + m_position, nBytesRead );
        m_position += nBytesRead;
        return nBytesRead;
    }

    uintmax_t
    seek( long long int, int ) override
    {
        throw std::logic_error( "NonSeekableFileReader cannot seek!" );
    }

    [[nodiscard]] std::optional<uintmax_t>
    size() const override
    {
        return std::nullopt;
    }

    [[nodiscard]] uintmax_t
    tell() const override
    {
        return m_position;
    }

    void
    clearerr() override
    {
        m_eof = false;
    }

private:
    std::vector<char> m_data;
    const std::optional<size_t> m_throwAfterBytes;
    size_t m_position{ 0 };
    bool m_eof{ false };
    bool m_closed{ false };
};


/**
 * A seekable reader over in-memory data that deliberately reports no size, e.g., like a Python file object
 * that supports seeking but has no reliable length.
 */
class UnknownSizeFileReader final :
    public BufferViewFileReader
{
public:
    explicit
    UnknownSizeFileReader( std::vector<uint8_t> data ) :
        BufferViewFileReader( data.data(), data.size() ),
        m_data( std::move( data ) )
    {}

    [[nodiscard]] UniqueFileReader
    cloneRaw() const override
    {
        return std::make_unique<UnknownSizeFileReader>( m_data );
    }

    [[nodiscard]] std::optional<uintmax_t>
    size() const override
    {
        return std::nullopt;
    }

private:
    std::vector<uint8_t> m_data;
};


/**
 * A seekable in-memory reader that returns at most a configured number of bytes per read, for testing
 * algorithms that must handle short reads.
 */
class ShortReadFileReader final :
    public BufferViewFileReader
{
public:
    ShortReadFileReader( std::vector<unsigned char> data,
                         const size_t               maxBytesPerRead ) :
        BufferViewFileReader( data.data(), data.size() ),
        m_data( std::move( data ) ),
        m_maxBytesPerRead( maxBytesPerRead )
    {}

    [[nodiscard]] UniqueFileReader
    cloneRaw() const override
    {
        return std::make_unique<ShortReadFileReader>( m_data, m_maxBytesPerRead );
    }

    [[nodiscard]] size_t
    read( char* const  buffer,
          const size_t nMaxBytesToRead ) override
    {
        return BufferViewFileReader::read( buffer, std::min( nMaxBytesToRead, m_maxBytesPerRead ) );
    }

private:
    std::vector<unsigned char> m_data;
    const size_t m_maxBytesPerRead;
};


template<typename A,
         typename B>
void
requireEqual( const A&                   a,
              const B&                   b,
              const std::source_location location = std::source_location::current() )
{
    ++gnTests;
    if ( a != b ) {
        ++gnTestErrors;
        std::cerr << "[FAIL on line " << location.line() << "] " << a << " != " << b << "\n";
    }
}


void
require( const bool                 condition,
         const std::string&         conditionString,
         const std::source_location location = std::source_location::current() )
{
    ++gnTests;
    if ( !condition ) {
        ++gnTestErrors;
        std::cerr << "[FAIL on line " << location.line() << "] " << conditionString << "\n";
    }
}


#define REQUIRE_EQUAL( a, b ) requireEqual( a, b )  // NOLINT
#define REQUIRE( condition ) require( condition, #condition )  // NOLINT
#define REQUIRE_THROWS( condition ) require( \
            [&] () { \
                try { \
                    (void)condition; \
                } catch ( const std::exception& ) { \
                    return true; \
                } \
                return false; \
            } (), #condition )  // NOLINT


template<
    size_t   REPETITIONS,
    typename Functor,
    typename FunctorResult = std::invoke_result_t<Functor>
>
[[nodiscard]] std::pair<FunctorResult, std::vector<double> >
benchmarkFunction( Functor functor )
{
    std::optional<FunctorResult> result;
    std::vector<double> durations;
    for ( size_t i = 0; i < REPETITIONS; ++i ) {
        const auto t0 = now();
        const auto currentResult = functor();
        const auto t1 = now();
        durations.push_back( duration( t0, t1 ) );

        if ( !result ) {
            result = std::move( currentResult );
        } else if ( *result != currentResult ) {
            throw std::logic_error( "Function to benchmark returns indeterministic results!" );
        }
    }

    return { *result, durations };
}


template<
    size_t   REPETITIONS,
    typename Functor,
    typename SetupFunctor,
    typename FunctorResult = std::invoke_result_t<Functor, std::invoke_result_t<SetupFunctor> >
>
[[nodiscard]] std::pair<FunctorResult, std::vector<double> >
benchmarkFunction( SetupFunctor setup,
                   Functor      functor )
{
    decltype( setup() ) setupResult;
    try {
        setupResult = setup();
    } catch ( const std::exception& e ) {
        std::cerr << "Failed to run setup with exception: " << e.what() << "\n";
        return {};
    }

    std::optional<FunctorResult> result;
    std::vector<double> durations;
    for ( size_t i = 0; i < REPETITIONS; ++i ) {
        const auto t0 = now();
        auto currentResult = functor( setupResult );
        const auto t1 = now();
        durations.push_back( duration( t0, t1 ) );

        if ( !result ) {
            result = std::move( currentResult );
        } else if ( *result != currentResult ) {
            throw std::logic_error( "Function to benchmark returns indeterministic results!" );
        }
    }

    return { *result, durations };
}


class ThreadSafeStreamBuffer:
    public std::stringbuf
{
protected:
    /* Put area */

    std::streamsize
    xsputn( char_type const* s,
            std::streamsize  count ) override
    {
        const std::scoped_lock lock( m_mutex );
        return std::stringbuf::xsputn( s, count );
    }

    int
    overflow( int c ) override
    {
        const std::scoped_lock lock( m_mutex );
        return std::stringbuf::overflow( c );
    }

    /* Get area */

    std::streamsize
    showmanyc() override
    {
        throw std::logic_error( "Not supported!" );
    }

    int_type
    underflow() override
    {
        throw std::logic_error( "Not supported!" );
    }

    int_type
    uflow() override
    {
        throw std::logic_error( "Not supported!" );
    }

    std::streamsize
    xsgetn( char_type*      /* s */,
            std::streamsize /* count */ ) override
    {
        throw std::logic_error( "Not supported!" );
    }

    /* Locales */

    void
    imbue( const std::locale& /* loc */ ) override
    {
        throw std::logic_error( "Not supported!" );
    }

    /* Positioning */

    std::stringbuf*
    setbuf( char_type*      /* s */,
            std::streamsize /* n */ ) override
    {
        throw std::logic_error( "Not supported!" );
    }

    pos_type
    seekoff( off_type                /* off */,
             std::ios_base::seekdir  /* dir */,
             std::ios_base::openmode /* which */ = std::ios_base::in | std::ios_base::out ) override
    {
        throw std::logic_error( "Not supported!" );
    }

    pos_type
    seekpos( pos_type                /* pos */,
             std::ios_base::openmode /* which */ = std::ios_base::in | std::ios_base::out ) override
    {
        throw std::logic_error( "Not supported!" );
    }

    int
    sync() override
    {
        const std::scoped_lock lock( m_mutex );
        return std::stringbuf::sync();
    }

    /* Putback */

    int_type
    pbackfail( int_type /* c */ ) override
    {
        throw std::logic_error( "Not supported!" );
    }

private:
    std::recursive_mutex m_mutex;
};


class StreamInterceptor :
    public ThreadSafeStreamBuffer
{
public:
    explicit
    StreamInterceptor( std::ostream& out ) :
        m_out( out ),
        m_rdbuf( m_out.rdbuf( this ) )
    {}

    ~StreamInterceptor()
    {
        close();
    }

    void
    close()
    {
        if ( m_rdbuf.has_value() ) {
            /* Expected to return this and therefore can be ignored. */
            m_out.rdbuf( *m_rdbuf );
            m_rdbuf.reset();
        }
    }

    StreamInterceptor( const StreamInterceptor& ) = delete;
    StreamInterceptor( StreamInterceptor&& ) = delete;
    StreamInterceptor& operator=( const StreamInterceptor& ) = delete;
    StreamInterceptor& operator=( StreamInterceptor&& ) = delete;

private:
    std::ostream& m_out;
    std::optional<std::basic_streambuf<char>*> m_rdbuf;
};


struct CLIResult
{
    int exitCode{ 1 };
    std::string out;
    std::string err;
};


template<typename EntryPoint>
CLIResult
callCLI( const std::string&              programName,
         EntryPoint                      entryPoint,
         const std::vector<std::string>& arguments,
         const bool                      expectSuccess = true )
{
    std::vector<const char*> rawArguments;
    rawArguments.reserve( arguments.size() + 1 );
    rawArguments.emplace_back( programName.c_str() );
    for ( const auto& argument : arguments ) {
        rawArguments.emplace_back( argument.c_str() );
    }

    StreamInterceptor coutInterceptor{ std::cout };
    StreamInterceptor cerrInterceptor{ std::cerr };

    CLIResult result;
    std::optional<std::string> caughtException;
    try {
        result.exitCode = entryPoint( static_cast<int>( rawArguments.size() ), rawArguments.data() );
    } catch ( const std::exception& exception ) {
        caughtException = exception.what();
    } catch ( ... ) {
        caughtException = "Caught exception that is not derived from std::exception!";
    }
    result.out = coutInterceptor.str();
    result.err = cerrInterceptor.str();
    coutInterceptor.close();
    cerrInterceptor.close();

    if ( caughtException ) {
        std::cerr << "Caught exception: " << *caughtException << "\n";
    }

    if ( expectSuccess && ( result.exitCode != 0 ) ) {
        std::cerr << "=== command line ===\n\n";
        for ( const auto& argument : arguments ) {
            std::cerr << argument << " ";
        }
        std::cerr << "\n\n";
        std::cerr << "=== stdout ===\n\n" << result.out << "\n\n";
        std::cerr << "=== stderr ===\n\n" << result.err << "\n\n";
        REQUIRE_EQUAL( result.exitCode, 0 );
    }
    return result;
}


/* error: 'std::filesystem::path' is unavailable: introduced in macOS 10.15.
 * Fortunately, this is only needed for the tests, so the incomplete std::filesystem support
 * is not a problem for building the manylinux wheels on the pre 10.15 macOS kernel.
 * https://opensource.apple.com/source/xnu/xnu-2050.7.9/EXTERNAL_HEADERS/AvailabilityMacros.h.auto.html */
#if !defined(__APPLE_CC__ ) || ( defined(MAC_OS_X_VERSION_MIN_REQUIRED) \
    && MAC_OS_X_VERSION_MIN_REQUIRED >= MAC_OS_X_VERSION_10_15 )
class TemporaryDirectory
{
public:
    explicit
    TemporaryDirectory( std::filesystem::path path ) :
        m_path( std::move( path ) )
    {}

    TemporaryDirectory( TemporaryDirectory&& ) = default;

    TemporaryDirectory( const TemporaryDirectory& ) = delete;

    TemporaryDirectory&
    operator=( TemporaryDirectory&& ) = default;

    TemporaryDirectory&
    operator=( const TemporaryDirectory& ) = delete;

    ~TemporaryDirectory()
    {
        if ( !m_path.empty() ) {
            std::filesystem::remove_all( m_path );
        }
    }

    [[nodiscard]] operator std::filesystem::path() const
    {
        return m_path;
    }

    [[nodiscard]] const std::filesystem::path&
    path() const
    {
        return m_path;
    }

private:
    std::filesystem::path m_path;
};


[[nodiscard]] inline TemporaryDirectory
createTemporaryDirectory( const std::string& title = "tmpTest" )
{
    const std::filesystem::path tmpFolderName = title + "." + std::to_string( unixTimeInNanoseconds() );
    std::filesystem::create_directory( tmpFolderName );
    return TemporaryDirectory( tmpFolderName );
}
#endif
}  // namespace rapidgzip
