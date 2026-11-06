#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <zlib.h>

#include "zlib.hpp"
#ifdef LIBRAPIDARCHIVE_WITH_ISAL
    #include "isal.hpp"
#endif


namespace rapidgzip::BGZF
{
enum class CompressionBackend
{
    ZLIB,
    ISAL,
};

/** Maximum total size of a BGZF block including header, extra field, payload, and footer. */
static constexpr size_t MAX_BLOCK_SIZE = 65536;
/** Maximum deflate payload that still leaves room for the BGZF header and footer. */
static constexpr size_t MAX_PAYLOAD_SIZE = MAX_BLOCK_SIZE - 18 - 8;

struct Block
{
    std::vector<uint8_t> data;
    size_t uncompressedSize{ 0 };
};


/**
 * The empty BGZF block that marks the end of a BGZF file. It is a valid gzip member with an empty
 * deflate stream and is required by the BGZF specification.
 * @see https://samtools.github.io/hts-specs/SAMv1.pdf
 */
constexpr std::array<uint8_t, 28> END_OF_FILE_BLOCK{
    0x1F, 0x8B, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00,
    0x00, 0xFF, 0x06, 0x00, 0x42, 0x43, 0x02, 0x00,
    0x1B, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
};


[[nodiscard]] inline std::vector<uint8_t>
compressBlock( const uint8_t* const     input,
               const size_t             size,
               const int                compressionLevel,
               const CompressionBackend backend = CompressionBackend::ZLIB )
{
    if ( ( size == 0 ) || ( size > MAX_BLOCK_SIZE ) ) {
        return {};
    }

    std::vector<uint8_t> payload;
    switch ( backend )
    {
    case CompressionBackend::ZLIB:
        payload = rapidgzip::compressWithZlib<std::vector<uint8_t> >(
            { input, size }, rapidgzip::CompressionStrategy::DEFAULT, {},
            rapidgzip::ContainerFormat::DEFLATE, compressionLevel );
        break;
    case CompressionBackend::ISAL:
    #ifdef LIBRAPIDARCHIVE_WITH_ISAL
        payload = rapidgzip::compressWithIsal<std::vector<uint8_t> >(
            { input, size }, {}, IGZIP_DEFLATE, compressionLevel );
        break;
    #else
        throw std::invalid_argument( "ISA-L compression support is not enabled in this build." );
    #endif
    }

    if ( payload.size() > MAX_PAYLOAD_SIZE ) {
        return {};
    }

    const auto totalSize = 18U + payload.size() + 8U;
    std::vector<uint8_t> block( totalSize );
    static constexpr std::array<uint8_t, 12> HEADER = {
        0x1F, 0x8B, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x06, 0x00
    };
    std::copy( HEADER.begin(), HEADER.end(), block.begin() );
    block[12] = 'B';
    block[13] = 'C';
    block[14] = 0x02;
    block[15] = 0x00;
    const auto bsize = static_cast<uint16_t>( totalSize - 1U );
    block[16] = static_cast<uint8_t>( bsize & 0xFFU );
    block[17] = static_cast<uint8_t>( bsize >> 8U );
    std::copy( payload.begin(), payload.end(), block.begin() + 18 );

    auto crc = ::crc32( 0L, Z_NULL, 0 );
    crc = ::crc32( crc, reinterpret_cast<const Bytef*>( input ), static_cast<uInt>( size ) );
    const auto isize = static_cast<uint32_t>( size );
    auto footer = block.end() - 8;
    for ( size_t i = 0; i < 4; ++i ) {
        footer[i] = static_cast<uint8_t>( ( crc >> ( 8U * i ) ) & 0xFFU );
        footer[4 + i] = static_cast<uint8_t>( ( isize >> ( 8U * i ) ) & 0xFFU );
    }

    return block;
}


/**
 * Compresses one input range into one or more BGZF blocks. A block that would exceed the 16-bit BSIZE
 * field is split in half and retried, which only happens for essentially incompressible data.
 */
[[nodiscard]] inline std::vector<Block>
compressBlocks( const uint8_t* const     input,
                const size_t             size,
                const int                compressionLevel,
                const CompressionBackend backend = CompressionBackend::ZLIB )
{
    std::vector<Block> result;
    if ( size == 0 ) {
        return result;
    }

    const auto compressRange =
        [&] ( const auto&          self,
              const uint8_t* const data,
              const size_t         length )
        {
            if ( length == 0 ) {
                return;
            }

            auto block = compressBlock( data, length, compressionLevel, backend );
            if ( !block.empty() ) {
                result.push_back( Block{ std::move( block ), length } );
                return;
            }

            if ( length == 1 ) {
                throw std::runtime_error( "Cannot fit a one-byte BGZF block into the 16-bit BSIZE field." );
            }
            const auto firstSize = length / 2U;
            self( self, data, firstSize );
            self( self, data + firstSize, length - firstSize );
        };

    compressRange( compressRange, input, size );
    return result;
}
}  // namespace rapidgzip
