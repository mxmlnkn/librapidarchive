#pragma once

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <memory>
#include <span>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

#include "FileReader.hpp"


namespace rapidgzip
{
class BufferViewFileReader :
    public FileReader
{
public:
    explicit
    BufferViewFileReader( const std::span<const std::byte> buffer ) noexcept :
        m_buffer( buffer )
    {}

    explicit
    BufferViewFileReader( const std::span<const char> buffer ) noexcept :
        m_buffer( reinterpret_cast<const std::byte*>( buffer.data() ), buffer.size() )
    {}

    explicit
    BufferViewFileReader( const std::span<const unsigned char> buffer ) noexcept :
        m_buffer( reinterpret_cast<const std::byte*>( buffer.data() ), buffer.size() )
    {}

    [[nodiscard]] UniqueFileReader
    cloneRaw() const override
    {
        return std::make_unique<BufferViewFileReader>( m_buffer );
    }

    /* Copying is simply not allowed because that might interfere with the file position state, use SharedFileReader! */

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
        return m_bufferPosition >= m_buffer.size();
    }

    [[nodiscard]] bool
    fail() const override
    {
        return false;
    }

    [[nodiscard]] int
    fileno() const override
    {
        throw std::invalid_argument( "Trying to get fileno of an in-memory or closed file!" );
    }

    [[nodiscard]] bool
    seekable() const override
    {
        return true;
    }

    [[nodiscard]] size_t
    read( char*  buffer,
          size_t nMaxBytesToRead ) override
    {
        if ( closed() ) {
            throw ReaderClosed();
        }

        if ( ( nMaxBytesToRead == 0 ) || ( m_bufferPosition >= m_buffer.size() ) ) {
            return 0;
        }

        const auto nBytesToReadFromBuffer = static_cast<size_t>(
            std::min<uintmax_t>( m_buffer.size() - m_bufferPosition, nMaxBytesToRead ) );
        if ( buffer != nullptr ) {
            std::memcpy( buffer, m_buffer.data() + static_cast<size_t>( m_bufferPosition ), nBytesToReadFromBuffer );
        }
        m_bufferPosition += nBytesToReadFromBuffer;
        return nBytesToReadFromBuffer;
    }

    uintmax_t
    seek( long long int offset,
          int           origin = SEEK_SET ) override
    {
        if ( closed() ) {
            throw ReaderClosed();
        }

        const auto newBufferPosition = resolveOffset( offset, origin );

        /* An in-memory view cannot seek outside its contents. effectiveOffset() would silently clamp to the end. */
        if ( ( newBufferPosition < 0 ) || ( static_cast<uintmax_t>( newBufferPosition ) > m_buffer.size() ) ) {
            throw std::invalid_argument( "Cannot seek outside of in-memory file range!" );
        }

        m_bufferPosition = static_cast<uintmax_t>( newBufferPosition );
        return tell();
    }

    [[nodiscard]] std::optional<uintmax_t>
    size() const override
    {
        return m_buffer.size();
    }

    [[nodiscard]] uintmax_t
    tell() const override
    {
        return m_bufferPosition;
    }

    void
    clearerr() override
    {}

protected:
    bool m_closed{ false };
    const std::span<const std::byte> m_buffer;
    uintmax_t m_bufferPosition{ 0 };
};
}  // namespace rapidgzip
