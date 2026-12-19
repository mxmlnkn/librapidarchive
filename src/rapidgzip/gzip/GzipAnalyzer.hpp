#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sstream>
#include <utility>
#include <vector>

#include <core/common.hpp>
#include <core/Error.hpp>
#include <core/Statistics.hpp>
#include <filereader/FileReader.hpp>

#ifdef WITH_PYTHON_SUPPORT
    #include <filereader/Python.hpp>
#endif

#include "AnalyzeFeatures.hpp"
#include "adler32.hpp"
#include "crc32.hpp"
#include "definitions.hpp"
#include "deflate.hpp"
#include "gzip.hpp"
#include "format.hpp"


namespace rapidgzip::deflate
{
[[nodiscard]] inline std::string
escapeNonPrintable( std::string_view value )
{
    static constexpr char HEX_DIGITS[] = "0123456789abcdef";

    std::string result;
    result.reserve( value.size() );
    for ( const auto character : value ) {
        const auto byte = static_cast<unsigned char>( character );
        if ( byte == '\\' ) {
            result += "\\\\";
        } else if ( ( byte >= 0x20U ) && ( byte <= 0x7EU ) ) {
            result.push_back( static_cast<char>( byte ) );
        } else {
            result += "\\x";
            result.push_back( HEX_DIGITS[byte >> 4U] );
            result.push_back( HEX_DIGITS[byte & 0x0FU] );
        }
    }
    return result;
}


template<typename Container>
[[nodiscard]] inline std::string
formatHeaderField( const gzip::HeaderField<Container>& field,
                   const size_t                        maxDisplayBytes = 256 )
{
    if ( field.data.empty() ) {
        return field.size == 0 ? std::string{} : "<not captured, " + std::to_string( field.size ) + " B>";
    }

    const auto data = std::string_view{
        reinterpret_cast<const char*>( field.data.data() ), field.data.size() };
    const auto displayedBytes = std::min( data.size(), maxDisplayBytes );
    auto result = escapeNonPrintable( data.substr( 0, displayedBytes ) );
    if ( field.skippedBytes() > 0 ) {
        result += " ... (" + std::to_string( field.size ) + " B total, "
                  + std::to_string( field.skippedBytes() ) + " B not captured)";
    } else if ( data.size() > displayedBytes ) {
        result += " ... (" + std::to_string( field.size ) + " B total, "
                  + std::to_string( field.size - displayedBytes ) + " B not shown)";
    }
    return result;
}


inline void
analyzeExtraString( std::string_view extra,
                    std::string_view prefix = "" )
{
    if ( extra.empty() ) {
        return;
    }

    if ( ( extra.size() == 6 )
         && ( extra[0] == 'B' )   // BGZF subfield ID "BC"
         && ( extra[1] == 'C' )
         && ( extra[2] == 0x02 )  // subfield length is 2 B
         && ( extra[3] == 0x00 ) )
    {
        const auto blockSize = ( static_cast<uint16_t>( static_cast<uint8_t>( extra[5] ) ) << 8U )
                                 + static_cast<uint8_t>( extra[4] ) + 1U;
        std::cout << prefix << "BGZF Metadata: Compressed Block Size: " << blockSize << "\n";
    }

    if ( ( extra.size() == 8 )
         && ( extra[0] == 'I' )   // "Indexed Gzip" subfield ID "IG"
         && ( extra[1] == 'G' )
         && ( extra[2] == 0x04 )  // subfield length is 4 B
         && ( extra[3] == 0x00 ) )
    {
        uint32_t blockSize{ 0 };
        for ( size_t i = 0; i < 4; ++i ) {
            blockSize |= static_cast<uint32_t>( static_cast<uint8_t>( extra[4 + i] ) ) << ( i * 8U );
        }
        std::cout << prefix << "Indexed Gzip (pgzip, mgzip) Metadata: Compressed Block Size: " << blockSize << "\n";
    }

    /**
     * @verbatim
     * mzip --help
     * > Compresses data from stdin and outputs the GZip-compressed bytes to stdout.
     * > Compressed data may be decompressed with any GZip utility single-threaded, or use MiGz to decompress it
     *   using multiple threads
     * > Optional arguments:
     * >     -t [thread count] : sets the number of threads to use (default = 2 * number of logical cores)
     * >     -b : sets the block size, in bytes (default = 512KB)
     * >     -0, -1, -2...-#...-9 : sets the compression level (0 = no compression, 1 = fastest compression,
     * >                                                        9 = best compression; default = 9)
     * > Compressing stdin using 48 threads, blocks of size 524288, and compression level 9
     * @endverbatim
     * -> The default block size 512 KB is very usable for rapidgzip!
     */
    if ( ( extra.size() == 8 )
         && ( extra[0] == 'M' )   // "MiGz" subfield ID "IG"
         && ( extra[1] == 'Z' )
         && ( extra[2] == 0x04 )  // subfield length is 4 B
         && ( extra[3] == 0x00 ) )
    {
        uint32_t blockSize{ 0 };
        for ( size_t i = 0; i < 4; ++i ) {
            blockSize |= static_cast<uint32_t>( static_cast<uint8_t>( extra[4 + i] ) ) << ( i * 8U );
        }
        /* The size is the deflate stream size (excluding the size for the gzip header and footer). */
        std::cout << prefix << "MiGz Metadata: Compressed Deflate Stream Size: " << blockSize << "\n";
    }

    if ( ( extra.size() == 12 )
         && ( extra[0] == 'Q' )   // "QATzip" subfield ID "QZ"
         && ( extra[1] == 'Z' )
         && ( extra[2] == 0x08 )  // subfield length is 8 B
         && ( extra[3] == 0x00 ) )
    {
        uint32_t chunkSize{ 0 };
        for ( size_t i = 0; i < 4U; ++i ) {
            chunkSize |= static_cast<uint32_t>( static_cast<uint8_t>( extra[4 + i] ) ) << ( i * 8U );
        }
        uint32_t blockSize{ 0 };
        for ( size_t i = 0; i < 4U; ++i ) {
            blockSize |= static_cast<uint32_t>( static_cast<uint8_t>( extra[8 + i] ) ) << ( i * 8U );
        }
        std::cout << prefix << "QATzip Metadata: Compressed Deflate Stream Size: " << blockSize
                  << ", Decompressed Stream Size: " << chunkSize << "\n";
        /* Based on further --analyze output, the "chunk size" seems to be the decompressed deflate / gzip stream size,
         * while the block size seems to be the compressed deflate stream size, i.e., without gzip header and footer. */
    }

    /**
     * @verbatim
     * pgzf -h
     * > PGZF: Parallel blocked gzip file IO
     * > Author: Jue Ruan <ruanjue@caas.cn>
     * > Version: 1.0
     * > [...]
     * >  -b <int>    Block size in MB, 1 ~ 256 [1]
     * >              '-b 1,8000' means 1 MB block size + 8000 blocks per group
     * >              that is one indexed group contains 8000 * 1MB bytes original data
     * @endverbatim
     * -> 1 MiB default block size is also very usable for rapidgzip. And first-class support for this file
     *    type would make much sense because in contrast to 32 KB blocks, it might take up to 25 % of the
     *    chunk size to arrive at a gzip stream boundary, which enables the ISA-L fastpath.
     */
    if ( ( extra.size() >= 8 )
         && ( extra[0] == 'Z' )   // "PGZF" subfield ID "ZC"
         && ( extra[1] == 'C' )
         && ( extra[2] == 0x04 )  // subfield length is 4 B
         && ( extra[3] == 0x00 ) )
    {
        uint32_t blockSize{ 0 };
        for ( size_t i = 0; i < 4; ++i ) {
            blockSize |= static_cast<uint32_t>( static_cast<uint8_t>( extra[4 + i] ) ) << ( i * 8U );
        }
        /* The size is the deflate stream size (excluding the size for the gzip header and footer). */
        std::cout << prefix << "PGZF Metadata: Compressed Deflate Stream Size: " << blockSize;

        if ( ( extra.size() == 20 )
             && ( extra[8] == 'G' )   // "PGZF" "group compressed" subfield ID "GC"
             && ( extra[9] == 'C' )
             && ( extra[10] == 0x08 )  // subfield length is 8 B
             && ( extra[11] == 0x00 ) )
        {
            uint64_t compressedGroupSize{ 0 };
            for ( size_t i = 0; i < 8; ++i ) {
                compressedGroupSize |= static_cast<uint64_t>( static_cast<uint8_t>( extra[12 + i] ) ) << ( i * 8U );
            }
            std::cout << ", Compressed Group Size: " << compressedGroupSize;
        }

        if ( ( extra.size() >= 20 )
             && ( extra[8] == 'I' )   // "PGZF" "index" subfield ID "GC"
             && ( extra[9] == 'X' )
             && ( extra[10] == 0x08 )  // subfield length is 8 B
             && ( extra[11] == 0x00 ) )
        {
            /* Index stores: nbin * {bzsize:u4i, busize:u4i}
             * @see https://github.com/ruanjue/pgzf/blob/d88a2730d1767b5f0e9ce86f7b2fa698335eb7dc/pgzf.h#L150 */
            std::cout << ", Index Data";
        }

        std::cout << "\n";
    }

    /**
     * Extra Field
     * @verbatim
     * +---+---+---+---+==================================+
     * |SI1|SI2|  LEN  |... LEN bytes of subfield data ...|
     * +---+---+---+---+==================================+
     * @endverbatim
     * subfieldID1 = 'R';
     * subfieldID2 = 'A';
     * subfieldLength =  6 + (int) tmpCount * 2;
     *
     * @verbatim
     * Random Access Field
     * +---+---+---+---+---+---+===============================+
     * |  VER  | CHLEN | CHCNT |  ... CHCNT words of data ...  |
     * +---+---+---+---+---+---+===============================+
     * @endverbatim
     * subfieldVersion = 1;
     * chunkLength = bufferSize;
     * chunkCount = (int) tmpCount;
     * chunks = new int[chunkCount];
     * // Calculate total length
     * extraLength = subfieldLength + 4;
     * headerLength = GZIP_HEADER_LEN + extraLength;
     * filename = null;
     * comment = null;
     *
     * @see https://codeberg.org/miurahr/dictzip-java/src/commit/25bb56c6b2215a1ebfd5689dbc444e276edc166c/dictzip-lib/
     *      src/main/java/org/dict/zip/DictZipHeader.java#L115-L140
     * @note Unfortunately "gradle build" fails and the CLI tool is not on the releases page.
     */
    if ( ( extra.size() >= 10 )
         && ( extra[0] == 'R' )   // "dictzip" subfield ID "RA" (random access)
         && ( extra[1] == 'A' ) )
    {
        std::cout << prefix << "Dictzip Metadata\n";
    }
}


[[nodiscard]] inline std::string
formatValueStatistics( const std::vector<std::pair<double, uint64_t> >& valueCounts,
                       const std::string_view                           unit )
{
    const auto total =
        std::accumulate( valueCounts.begin(), valueCounts.end(), uint64_t( 0 ),
                         [] ( const uint64_t sum, const auto& valueCount ) { return sum + valueCount.second; } );
    if ( total == 0 ) {
        return "Count: 0";
    }

    const auto valueAt =
        [&valueCounts] ( const uint64_t index )
        {
            uint64_t cumulative{ 0 };
            for ( const auto& [value, count] : valueCounts ) {
                cumulative += count;
                if ( index < cumulative ) {
                    return value;
                }
            }
            return valueCounts.back().first;
        };

    const auto percentile =
        [&valueAt, total] ( const double quantile )
        {
            if ( total <= 1 ) {
                return valueAt( 0 );
            }

            const auto position = quantile * static_cast<double>( total - 1 );
            const auto lower = static_cast<uint64_t>( std::floor( position ) );
            const auto upper = static_cast<uint64_t>( std::ceil( position ) );
            const auto fraction = position - static_cast<double>( lower );
            return valueAt( lower ) * ( 1.0 - fraction ) + valueAt( upper ) * fraction;
        };

    std::stringstream result;
    result << "Count: " << total
           << ", min: " << formatStatisticValue( valueCounts.front().first )
           << ", p25: " << formatStatisticValue( percentile( 0.25 ) )
           << ", median: " << formatStatisticValue( percentile( 0.5 ) )
           << ", p75: " << formatStatisticValue( percentile( 0.75 ) )
           << ", p90: " << formatStatisticValue( percentile( 0.90 ) )
           << ", p99: " << formatStatisticValue( percentile( 0.99 ) )
           << ", max: " << formatStatisticValue( valueCounts.back().first );
    if ( !unit.empty() ) {
        result << " " << unit;
    }
    return std::move( result ).str();
}


template<typename T>
[[nodiscard]] std::string
formatValueStatistics( const std::vector<T>&  values,
                       const std::string_view unit )
{
    if ( values.empty() ) {
        return "Count: 0";
    }

    auto sorted = values;
    std::sort( sorted.begin(), sorted.end() );

    std::vector<std::pair<double, uint64_t> > valueCounts;
    valueCounts.reserve( sorted.size() );
    for ( const auto value : sorted ) {
        const auto doubleValue = static_cast<double>( value );
        if ( valueCounts.empty() || ( valueCounts.back().first != doubleValue ) ) {
            valueCounts.emplace_back( doubleValue, 1 );
        } else {
            valueCounts.back().second += 1;
        }
    }

    return formatValueStatistics( valueCounts, unit );
}


template<size_t N>
[[nodiscard]] std::string
formatValueStatistics( const std::array<uint64_t, N>& counts,
                       const size_t                   minValue,
                       const std::string_view         unit )
{
    std::vector<std::pair<double, uint64_t> > valueCounts;
    for ( size_t i = 0; i < counts.size(); ++i ) {
        if ( counts[i] > 0 ) {
            valueCounts.emplace_back( static_cast<double>( minValue ) + static_cast<double>( i ),
                                      counts[i] );
        }
    }
    return formatValueStatistics( valueCounts, unit );
}


[[nodiscard]] inline rapidgzip::Error
analyze( UniqueFileReader        inputFile,
         const bool              verbose = false,
         const AnalyzeFeatureSet features = AnalyzeFeatureSet::all(),
         const size_t            maxCapturedHeaderFieldSize = gzip::DEFAULT_MAX_CAPTURED_FIELD_SIZE )
{
    using namespace rapidgzip;
    using Block = rapidgzip::deflate::Block</* Statistics */ true>;

    Error gzipHeaderError = Error::NONE;
    std::optional<Error> checksumError;
    const auto detectedFormat = determineFileTypeAndOffset( inputFile, &gzipHeaderError );
    if ( !detectedFormat ) {
        throw std::invalid_argument( formatFileTypeDetectionError( gzipHeaderError ) );
    }

    const auto fileType = detectedFormat->first;
    std::optional<gzip::Header> gzipHeader;
    std::optional<zlib::Header> zlibHeader;
    const auto blockHolder = std::make_unique<Block>();
    auto& block = *blockHolder;
    block.setTrackBackreferences( true );

    uintmax_t totalBytesRead = 0;
    uintmax_t streamBytesRead = 0;

    size_t totalBlockCount = 0;
    size_t streamBlockCount = 0;
    size_t streamCount = 0;

    uintmax_t headerOffset = 0;

    std::vector<size_t> precodeCodeLengths;
    std::vector<size_t> distanceCodeLengths;
    std::vector<size_t> literalCodeLengths;

    std::vector<uintmax_t> encodedStreamSizes;
    std::vector<uintmax_t> decodedStreamSizes;

    std::vector<uintmax_t> encodedBlockSizes;
    std::vector<uintmax_t> decodedBlockSizes;
    std::vector<double> compressionRatios;
    std::map<deflate::CompressionType, size_t> compressionTypes;

    std::map<std::vector<uint8_t>, size_t> precodeCodings;
    std::map<std::vector<uint8_t>, size_t> distanceCodings;
    std::map<std::vector<uint8_t>, size_t> literalCodings;

    std::array<uint64_t, MAX_WINDOW_SIZE + 1> globalUsedWindowSymbols{};
    std::array<uint64_t, MAX_RUN_LENGTH + 1> globalbackReferenceLengths{};
    Histogram<uint16_t> globalUsedWindowSymbolsHistogram( /* min */ 0, MAX_WINDOW_SIZE, /* bins */ 32, "Bytes" );
    Histogram<uint16_t> globalBackReferenceLengthHistogram( /* min */ 3, MAX_RUN_LENGTH, /* bins */ 32, "Bytes" );
    std::vector<size_t> farthestBackreferences;

    CRC32Calculator crc32Calculator;
    Adler32Calculator adler32Calculator;

    gzip::BitReader bitReader{ std::move( inputFile ) };

    while ( true ) {
        /* Only padding after a member is valid. Leading zeros are not a valid stream start, matching GNU gzip
         * and the decoder. Zeros followed by another member are trailing garbage, also like the decoder. Do not
         * skip zeros inside a member because the next deflate block may legitimately start with a zero byte. */
        const auto atMemberBoundary =
            [&] ()
            {
                switch ( fileType )
                {
                case FileType::NONE:
                    throw std::invalid_argument( "Failed to detect a valid file format." );
                case FileType::BZIP2:
                    throw std::invalid_argument( "Detected bzip2 format, for which analyzing is not yet supported." );
                case FileType::GZIP:
                case FileType::BGZF:
                    return !gzipHeader;
                case FileType::ZLIB:
                    return !zlibHeader;
                case FileType::DEFLATE:
                    return false;
                }
                return false;
            } ();
        if ( atMemberBoundary && ( streamCount > 0 ) && !bitReader.eof() ) {
            if ( gzip::skipZeroPadding( bitReader ) == gzip::ZeroPaddingResult::NONZERO_AFTER_ZERO_PADDING ) {
                std::cerr << "Encountered non-zero data after trailing zero padding!\n";
                return Error::INVALID_GZIP_HEADER;
            }
        }
        /* BitReader::eof() cannot detect the end of an unknown-size stream, so probe for one more bit. */
        auto atEndOfFile = bitReader.eof();
        if ( !atEndOfFile ) {
            try {
                (void)bitReader.peek<1>();
            } catch ( const EndOfFileReached& ) {
                atEndOfFile = true;
            }
        }
        if ( atEndOfFile ) {
            /* EOF inside a member without its footer, or before the final raw DEFLATE block, is a truncated stream. */
            if ( gzipHeader || zlibHeader || ( ( fileType == FileType::DEFLATE ) && !block.isLastBlock() ) ) {
                std::cerr << "Encountered EOF inside gzip/zlib stream!\n";
                return Error::END_OF_FILE;
            }
            if ( features.contains( AnalyzeFeature::STREAM_INFO ) ) {
                std::cout << "Bit reader EOF reached at " << formatBits( bitReader.tell() ) << "\n";
            }
            break;
        }

    #ifdef WITH_PYTHON_SUPPORT
        checkPythonSignalHandlers();
    #endif

        switch ( fileType )
        {
        case FileType::NONE:
            throw std::invalid_argument( "Failed to detect a valid file format." );

        case FileType::BZIP2:
            throw std::invalid_argument( "Detected bzip2 format, for which analyzing is not yet supported." );

        case FileType::BGZF:
        case FileType::GZIP:
            if ( !gzipHeader ) {
                headerOffset = bitReader.tell();

                const auto [header, error] = gzip::readHeader( bitReader, maxCapturedHeaderFieldSize );
                if ( error != Error::NONE ) {
                    std::cerr << "Encountered error: " << toString( error ) << " while trying to read gzip header!\n";
                    return error;
                }

                crc32Calculator.reset();
                gzipHeader = header;
                block.reset();
                block.setTrackBackreferences( true );
                block.setInitialWindow();

                /* Analysis Information */

                streamCount += 1;
                streamBlockCount = 0;
                streamBytesRead = 0;

                if ( features.contains( AnalyzeFeature::STREAM_INFO ) ) {
                    std::cout << "Gzip header:\n";
                    std::cout << "    Gzip Stream Count   : " << streamCount << "\n";
                    std::cout << "    Compressed Offset   : " << formatBits( headerOffset ) << "\n";
                    std::cout << "    Uncompressed Offset : " << totalBytesRead << " B\n";
                    if ( header.fileName ) {
                        std::cout << "    File Name           : " << formatHeaderField( *header.fileName ) << "\n";
                    }
                    std::cout << "    Modification Time   : " << header.modificationTime << "\n";
                    std::cout << "    OS                  : " << gzip::getOperatingSystemName( header.operatingSystem )
                              << "\n";
                    std::cout << "    Flags               : " << gzip::getExtraFlagsDescription( header.extraFlags )
                              << "\n";
                    if ( header.comment ) {
                        std::cout << "    Comment             : " << formatHeaderField( *header.comment ) << "\n";
                    }
                    if ( header.extra ) {
                        std::cout << "    Extra               : " << header.extra->size << " B: "
                                  << formatHeaderField( *header.extra ) << "\n";
                        if ( header.extra->data.size() == header.extra->size ) {
                            const auto extraView =
                                header.extra->data.empty()
                                ? std::string_view{}
                                : std::string_view( reinterpret_cast<const char*>( header.extra->data.data() ),
                                                    header.extra->data.size() );
                            analyzeExtraString( extraView, "        " );
                        }
                    }
                    if ( header.crc16 ) {
                        std::stringstream crc16String;
                        crc16String << std::hex << std::setw( 16 ) << std::setfill( '0' ) << *header.crc16;
                        std::cout << "    CRC16               : 0x" << crc16String.str() << "\n";
                    }
                    std::cout << "\n";
                }
            }
            break;

        case FileType::ZLIB:
            if ( !zlibHeader ) {
                headerOffset = bitReader.tell();

                const auto [header, error] = zlib::readHeader( bitReader );
                if ( error != Error::NONE ) {
                    std::cerr << "Encountered error: " << toString( error ) << " while trying to read zlib header!\n";
                    return error;
                }

                adler32Calculator.reset();
                zlibHeader = header;
                block.reset();
                block.setTrackBackreferences( true );
                block.setInitialWindow();

                /* Analysis Information */

                streamCount += 1;
                streamBlockCount = 0;
                streamBytesRead = 0;

                if ( features.contains( AnalyzeFeature::STREAM_INFO ) ) {
                    std::cout << "Zlib header:\n";
                    std::cout << "    Gzip Stream Count   : " << streamCount << "\n";
                    std::cout << "    Compressed Offset   : " << formatBits( headerOffset ) << "\n";
                    std::cout << "    Uncompressed Offset : " << totalBytesRead << " B\n";
                    std::cout << "    Window Size         : " << header.windowSize << "\n";
                    std::cout << "    Compression Level   : " << toString( header.compressionLevel ) << "\n";
                    std::cout << "    Dictionary ID       : " << header.dictionaryID << "\n";
                    std::cout << "\n";
                }
            }
            break;

        case FileType::DEFLATE:
            break;
        }

        const auto blockOffset = bitReader.tell();
        {
            const auto error = block.readHeader( bitReader );
            if ( error != Error::NONE ) {
                std::cerr << "Encountered error: " << toString( error )
                          << " while trying to read deflate header!\n";
                return error;
            }
        }
        const auto blockDataOffset = bitReader.tell();

        uintmax_t uncompressedBlockSize = 0;
        const auto uncompressedBlockOffset = totalBytesRead;
        const auto uncompressedBlockOffsetInStream = streamBytesRead;

        block.symbolTypes.literal = 0;
        block.symbolTypes.backreference = 0;
        block.symbolTypes.copies = 0;

        while ( !block.eob() ) {
            const auto [buffers, error] = block.read( bitReader, std::numeric_limits<size_t>::max() );
            const auto nBytesRead = buffers.size();
            if ( error != Error::NONE ) {
                std::cerr << "Encountered error: " << toString( error ) << " while decompressing deflate block.\n";
                return error;
            }
            totalBytesRead += nBytesRead;
            streamBytesRead += nBytesRead;

            /* No output necessary for analysis. */

            uncompressedBlockSize += nBytesRead;

            for ( const auto& buffer : buffers.data ) {
                crc32Calculator.update( reinterpret_cast<const char*>( buffer.data() ), buffer.size() );
                if ( fileType == FileType::ZLIB ) {
                    adler32Calculator.update( buffer.data(), buffer.size() );
                }
            }
        }

        /* Analysis Information */

        encodedBlockSizes.emplace_back( bitReader.tell() - blockOffset );
        decodedBlockSizes.emplace_back( uncompressedBlockSize );

        streamBlockCount += 1;
        totalBlockCount += 1;

        const auto compressedSizeInBits = bitReader.tell() - blockOffset;
        const auto compressionRatio = static_cast<double>( uncompressedBlockSize ) /
                                      static_cast<double>( compressedSizeInBits ) * BYTE_SIZE;
        compressionRatios.emplace_back( compressionRatio );

        const auto [compressionTypeCount, wasInserted] = compressionTypes.try_emplace( block.compressionType(), 1 );
        if ( !wasInserted ) {
            compressionTypeCount->second++;
        }

        const auto& backreferences = block.backreferences();
        const auto farthestBackreference =
            std::accumulate( backreferences.begin(), backreferences.end(),
                             uint16_t( 0 ), [] ( uint16_t max, const auto& reference ) {
                                 return std::max( max, reference.distance );
                             } );

        const auto printCodeLengthStatistics =
            [] ( const auto&  codeLengths,
                 const size_t codeLengthCountRead )
            {
                auto min = std::numeric_limits<uint32_t>::max();
                auto max = std::numeric_limits<uint32_t>::min();
                size_t nonZeroCount{ 0 };

                std::array<size_t, 128> lengthCounts{};

                for ( const auto codeLength : codeLengths ) {
                    if ( codeLength > 0 ) {
                        min = std::min<uint32_t>( min, static_cast<uint32_t>( codeLength ) );
                        max = std::max<uint32_t>( max, static_cast<uint32_t>( codeLength ) );
                        nonZeroCount++;
                    }
                    lengthCounts.at( codeLength )++;
                }

                std::stringstream result;
                result << nonZeroCount << " CLs in [" << min << ", " << max << "] out of " << codeLengthCountRead
                       << ": CL:Count, ";
                bool requiresComma{ false };
                for ( size_t codeLength = 0; codeLength < lengthCounts.size(); ++codeLength ) {
                    if ( requiresComma ) {
                        result << ", ";
                        requiresComma = false;
                    }

                    const auto count = lengthCounts[codeLength];
                    if ( count > 0 ) {
                        result << codeLength << ":" << count;
                        requiresComma = true;
                    }
                }

                return std::move( result ).str();
            };

        const auto formatSymbolType =
            [total = block.symbolTypes.literal + block.symbolTypes.backreference] ( const auto count )
            {
                std::stringstream result;
                result << count << " (" << static_cast<double>( count ) * 100.0 / static_cast<double>( total ) << " %)";
                return std::move( result ).str();
            };

        bool printedBlockInformation{ false };
        if ( features.contains( AnalyzeFeature::BLOCK_INFO ) ) {
            printedBlockInformation = true;
            std::cout
                << "Deflate block:\n"
                << "    Final Block                : " << ( block.isLastBlock() ? "True" : "False" ) << "\n"
                << "    Compression Type           : " << toString( block.compressionType() ) << "\n"
                << "    File Statistics:\n"
                << "        Total Block Count      : " << totalBlockCount << "\n"
                << "        Compressed Offset      : " << formatBits( blockOffset ) << "\n"
                << "        Uncompressed Offset    : " << uncompressedBlockOffset << " B\n"
                << "        Compressed Data Offset : " << formatBits( blockDataOffset ) << "\n"
                << "    Gzip Stream Statistics:\n"
                << "        Block Count            : " << streamBlockCount << "\n"
                << "        Compressed Offset      : " << formatBits( blockOffset - headerOffset ) << "\n"
                << "        Uncompressed Offset    : " << uncompressedBlockOffsetInStream << " B\n"
                << "    Farthest Backreference     : " << formatBytes( farthestBackreference ) << "\n"
                << "    Compressed Size            : " << formatBits( compressedSizeInBits ) << "\n"
                << "    Uncompressed Size          : " << uncompressedBlockSize << " B\n"
                << "    Compression Ratio          : " << compressionRatio << "\n";
        }
        if ( block.compressionType() == deflate::CompressionType::DYNAMIC_HUFFMAN ) {
            const std::span<const uint8_t> precodeCL{ block.precodeCL().data(), block.precodeCL().size() };
            const std::span<const uint8_t> distanceCL{ block.distanceAndLiteralCL().data() + block.codeCounts.literal,
                                                       block.codeCounts.distance };
            const std::span<const uint8_t> literalCL{ block.distanceAndLiteralCL().data(), block.codeCounts.literal };

            precodeCodings[std::vector<uint8_t>( precodeCL.begin(), precodeCL.end() )]++;
            distanceCodings[std::vector<uint8_t>( distanceCL.begin(), distanceCL.end() )]++;
            literalCodings[std::vector<uint8_t>( literalCL.begin(), literalCL.end() )]++;

            precodeCodeLengths.emplace_back( block.codeCounts.precode );
            distanceCodeLengths.emplace_back( block.codeCounts.distance );
            literalCodeLengths.emplace_back( block.codeCounts.literal );

            if ( features.contains( AnalyzeFeature::HUFFMAN_INFO ) ) {
                printedBlockInformation = true;
                if ( !features.contains( AnalyzeFeature::BLOCK_INFO ) ) {
                    std::cout << "Deflate block at " << formatBits( blockOffset ) << ":\n";
                }
                std::cout
                    << "    Huffman Alphabets:\n"
                    << "        Precode  : "
                    << printCodeLengthStatistics( precodeCL, block.codeCounts.precode ) << "\n"
                    << "        Distance : "
                    << printCodeLengthStatistics( distanceCL, block.codeCounts.distance ) << "\n"
                    << "        Literals : "
                    << printCodeLengthStatistics( literalCL, block.codeCounts.literal ) << "\n";
            }
        }
        if ( features.contains( AnalyzeFeature::BLOCK_INFO )
             && ( uncompressedBlockSize > 0 )
             && ( block.compressionType() != deflate::CompressionType::UNCOMPRESSED ) ) {
            std::cout
                << "    Symbol Types:\n"
                << "        Literal         : " << formatSymbolType( block.symbolTypes.literal ) << "\n"
                << "        Back-References : " << formatSymbolType( block.symbolTypes.backreference ) << "\n"
                << "        Copied Symbols  : " << block.symbolTypes.copies << " ("
                << static_cast<double>( block.symbolTypes.copies ) * 100.0
                   / static_cast<double>( uncompressedBlockSize ) << " %)\n";
        }

        /* Merge overlapping or adjacent back-references. */
        auto mergedBackreferences = backreferences;
        std::sort( mergedBackreferences.begin(), mergedBackreferences.end(),
                   [] ( const auto& a, const auto& b ) { return a.distance < b.distance; } );
        size_t currentRef = 0;
        for ( auto otherRef = currentRef + 1; otherRef < mergedBackreferences.size(); ++otherRef ) {
            const auto intersect =
                [] ( const auto& a, const auto& b ) {
                    return a.distance + a.length >= b.distance;
                };
            if ( intersect( mergedBackreferences[currentRef], mergedBackreferences[otherRef] ) ) {
                mergedBackreferences[currentRef].length = mergedBackreferences[otherRef].distance
                                                          + mergedBackreferences[otherRef].length
                                                          - mergedBackreferences[currentRef].distance;
            } else {
                ++currentRef;
                mergedBackreferences[currentRef] = mergedBackreferences[otherRef];
            }
        }
        mergedBackreferences.resize( std::min( backreferences.size(), currentRef + 1 ) );

        if ( features.contains( AnalyzeFeature::BLOCK_INFO ) ) {
            if ( verbose && ( uncompressedBlockSize > 0 ) ) {
                std::cout << "    Back-references to the preceding window:";
                for ( const auto& [distance, length] : backreferences ) {
                    std::cout << " " << length << "@" << distance;
                }
                std::cout << "\n";

                std::cout << "    Merged back-references to preceding window:";
                for ( const auto& [distance, length] : mergedBackreferences ) {
                    std::cout << " " << length << "@" << distance;
                }
                std::cout << "\n";
            }
            std::cout << "    Number of back-references        : " << backreferences.size() << "\n";
            std::cout << "    Number of merged back-references : " << mergedBackreferences.size() << "\n";
        }

        for ( const auto& [distance, length] : backreferences ) {
            globalBackReferenceLengthHistogram.merge( length );
            ++globalbackReferenceLengths.at( length );
        }

        if ( uncompressedBlockSize >= 32_Ki ) {
            std::vector<bool> usedWindowSymbols( 32_Ki, false );
            for ( const auto& [distance, length] : backreferences ) {
                const auto begin = static_cast<uint16_t>( saturatingSubtraction( 32_Ki, distance ) );
                const auto end = static_cast<uint16_t>( std::min( 32_Ki, static_cast<uint64_t>( begin ) + length ) );
                for ( auto it = usedWindowSymbols.begin() + begin; it != usedWindowSymbols.begin() + end; ++it ) {
                    *it = true;
                }
            }
            const auto usedWindowSymbolCount = std::count( usedWindowSymbols.begin(), usedWindowSymbols.end(), true );
            if ( features.contains( AnalyzeFeature::BLOCK_INFO ) ) {
                std::cout << "    Used window symbols              : " << usedWindowSymbolCount << " ("
                          << static_cast<double>( usedWindowSymbolCount ) / static_cast<double>( 32_Ki ) * 100.0
                          << " %)\n";
            }

            for ( size_t i = 0; i < usedWindowSymbols.size(); ++i ) {
                if ( usedWindowSymbols[i] ) {
                    globalUsedWindowSymbolsHistogram.merge( static_cast<uint16_t>( i ) );
                    ++globalUsedWindowSymbols.at( i );
                }
            }
        }
        if ( printedBlockInformation ) {
            std::cout << "\n";
        }

        farthestBackreferences.emplace_back( farthestBackreference );

        if ( !block.isLastBlock() ) {
            continue;
        }

        switch ( fileType )
        {
        case FileType::NONE:
            throw std::invalid_argument( "Failed to detect a valid file format." );

        case FileType::BZIP2:
            throw std::invalid_argument( "Detected bzip2 format, for which analyzing is not yet supported." );

        case FileType::BGZF:
        case FileType::GZIP:
        {
            const auto footer = gzip::readFooter( bitReader );

            std::stringstream crcAsString;
            crcAsString << "0x" << std::hex << std::setw( 8 ) << std::setfill( '0' ) << footer.crc32;
            if ( features.contains( AnalyzeFeature::STREAM_INFO ) ) {
                std::cout << "Gzip footer:\n";
                std::cout << "    Decompressed Size % 2^32  : " << footer.uncompressedSize << "\n";
                std::cout << "    CRC32                     : " << std::move( crcAsString ).str() << "\n";
            }

            if ( static_cast<uint32_t>( streamBytesRead ) != footer.uncompressedSize ) {
                std::stringstream message;
                message << "Mismatching size (" << static_cast<uint32_t>( streamBytesRead )
                        << " <-> footer: " << footer.uncompressedSize << ") for gzip stream!";
                throw std::runtime_error( std::move( message ).str() );
            }

            try {
                if ( crc32Calculator.verify( footer.crc32 ) ) {
                    std::cerr << "Validated CRC32 0x" << std::hex << crc32Calculator.crc32() << std::dec
                              << " for gzip stream.\n";
                }
            } catch ( const std::domain_error& exception ) {
                std::cerr << "CRC32 validation for gzip stream failed with: " << exception.what() << "\n";
                checksumError = Error::LENGTH_CHECKSUM_MISMATCH;
            }

            gzipHeader = {};

            encodedStreamSizes.emplace_back( bitReader.tell() - headerOffset );
            decodedStreamSizes.emplace_back( streamBytesRead );

            break;
        }

        case FileType::ZLIB:
        {
            const auto footer = zlib::readFooter( bitReader );

            std::stringstream checksumAsString;
            checksumAsString << "0x" << std::hex << std::setw( 8 ) << std::setfill( '0' ) << footer.adler32;
            if ( features.contains( AnalyzeFeature::STREAM_INFO ) ) {
                std::cout << "Zlib footer:\n";
                std::cout << "    Adler32 : " << std::move( checksumAsString ).str() << "\n";
            }

            try {
                if ( adler32Calculator.verify( footer.adler32 ) ) {
                    std::cerr << "Validated Adler32 0x" << std::hex << adler32Calculator.adler32() << std::dec
                              << " for zlib stream.\n";
                }
            } catch ( const std::domain_error& exception ) {
                std::cerr << "Adler32 validation for zlib stream failed with: " << exception.what() << "\n";
                checksumError = Error::LENGTH_CHECKSUM_MISMATCH;
            }

            zlibHeader = {};

            encodedStreamSizes.emplace_back( bitReader.tell() - headerOffset );
            decodedStreamSizes.emplace_back( streamBytesRead );

            break;
        }

        case FileType::DEFLATE:
            if ( const auto offset = bitReader.tell(); offset % BYTE_SIZE != 0 ) {
                bitReader.read( BYTE_SIZE - offset % BYTE_SIZE );
            }
            break;
        }
    }

    const auto printCategorizedDuration =
        [totalDuration = block.durations.readDynamicHeader + block.durations.readData] ( const double duration )
        {
            std::stringstream result;
            result << duration << " s (" << duration / totalDuration * 100 << " %)";
            return std::move( result ).str();
        };

    const auto printHeaderDuration =
        [totalDuration = block.durations.readDynamicHeader] ( const double duration )
        {
            std::stringstream result;
            result << duration << " s (" << duration / totalDuration * 100 << " %)";
            return std::move( result ).str();
        };

    const auto printAlphabetStatistics =
        [] ( const auto& counts )
        {
            size_t total{ 0 };
            size_t duplicates{ 0 };
            for ( const auto& [_, count] : counts ) {
                if ( count > 1 ) {
                    duplicates += count - 1;
                }
                total += count;
            }

            std::stringstream result;
            result << duplicates << " duplicates out of " << total << " ("
                   << static_cast<double>( duplicates ) * 100. / static_cast<double>( total ) << " %)";
            return std::move( result ).str();
        };

    if ( features.contains( AnalyzeFeature::PROFILE ) ) {
        std::cout
            << "\n\n== Benchmark Profile (Cumulative Times) ==\n"
            << "\n"
            << "readDynamicHuffmanCoding : " << printCategorizedDuration( block.durations.readDynamicHeader ) << "\n"
            << "readData                 : " << printCategorizedDuration( block.durations.readData ) << "\n"
            << "Dynamic Huffman Initialization in Detail:\n"
            << "    Read precode       : " << printHeaderDuration( block.durations.readPrecode ) << "\n"
            << "    Create precode HC  : " << printHeaderDuration( block.durations.createPrecodeHC ) << "\n"
            << "    Apply precode HC   : " << printHeaderDuration( block.durations.applyPrecodeHC ) << "\n"
            << "    Create distance HC : " << printHeaderDuration( block.durations.createDistanceHC ) << "\n"
            << "    Create literal HC  : " << printHeaderDuration( block.durations.createLiteralHC ) << "\n"
            << "\n"
            << "\n";
    }

    if ( features.contains( AnalyzeFeature::HUFFMAN_STATS ) ) {
        if ( ( precodeCodings.size() > 1 ) || ( distanceCodings.size() > 1 ) || ( literalCodings.size() > 1 ) ) {
            std::cout
                << "== Alphabet Statistics ==\n"
                << "\n"
                << "Precode  : " << printAlphabetStatistics( precodeCodings ) << "\n"
                << "Distance : " << printAlphabetStatistics( distanceCodings ) << "\n"
                << "Literals : " << printAlphabetStatistics( literalCodings ) << "\n"
                << "\n";
        }

        if ( precodeCodeLengths.size() > 1 ) {
            std::cout
                << "== Precode Code Length Count Distribution ==\n"
                << "\n"
                << formatValueStatistics( precodeCodeLengths, "code lengths" ) << "\n"
                << Histogram<size_t>{ precodeCodeLengths, /* bin count */ 8 }.plot()
                << "\n";
        }

        if ( distanceCodeLengths.size() > 1 ) {
            std::cout
                << "== Distance Code Length Count Distribution ==\n"
                << "\n"
                << formatValueStatistics( distanceCodeLengths, "code lengths" ) << "\n"
                << Histogram<size_t>{ distanceCodeLengths, /* bin count */ 8 }.plot()
                << "\n";
        }

        if ( literalCodeLengths.size() > 1 ) {
            std::cout
                << "== Literal Code Length Count Distribution ==\n"
                << "\n"
                << formatValueStatistics( literalCodeLengths, "code lengths" ) << "\n"
                << Histogram<size_t>{ literalCodeLengths, /* bin count */ 8 }.plot()
                << "\n"
                << "\n";
        }
    }

    if ( features.contains( AnalyzeFeature::BLOCK_STATS ) ) {
        if ( farthestBackreferences.size() > 1 ) {
            std::cout
                << "\n== Farthest Backreferences Distribution ==\n"
                << "\n"
                << formatValueStatistics( farthestBackreferences, "Bytes" ) << "\n"
                << Histogram<size_t>{ farthestBackreferences, 8, "Bytes" }.plot()
                << "\n";
        }

        if ( globalBackReferenceLengthHistogram.statistics().count > 3 /* 2 are always inserted for min, max! */ ) {
            std::cout
                << "\n== Histogram of Backreference Lengths ==\n"
                << "\n"
                << formatValueStatistics( globalbackReferenceLengths, 0, "Bytes" ) << "\n"
                << globalBackReferenceLengthHistogram.plot()
                << "\n";
        }

        std::cout << "Counts for each length in the range [3,258]:\n";
        for ( const auto count : globalbackReferenceLengths ) {
            std::cout << " " << count;
        }
        std::cout << "\n";

        if ( globalUsedWindowSymbolsHistogram.statistics().count > 3 /* 2 are always inserted for min, max! */ ) {
            std::cout
                << "\n== Histogram for Window Symbol Usage ==\n"
                << "\n"
                << formatValueStatistics( globalUsedWindowSymbols, 0, "Bytes" ) << "\n"
                << globalUsedWindowSymbolsHistogram.plot()
                << "\n";
        }

        /*    << "Counts for used symbols for each window offset in the range [0,32*1024]:\n";
        for ( const auto count : globalUsedWindowSymbols ) {
            std::cout << " " << count;
        }*/

        if ( totalBlockCount > 1 ) {
            std::cout
                << "\n"
                << "\n"
                << "== Encoded Block Size Distribution ==\n"
                << "\n"
                << formatValueStatistics( encodedBlockSizes, "bits" ) << "\n"
                << Histogram<uintmax_t>{ encodedBlockSizes, 8, "bits" }.plot()
                << "\n"
                << "\n"
                << "== Decoded Block Size Distribution ==\n"
                << "\n"
                << formatValueStatistics( decodedBlockSizes, "Bytes" ) << "\n"
                << Histogram<uintmax_t>{ decodedBlockSizes, 8, "Bytes" }.plot()
                << "\n"
                << "\n== Compression Ratio Distribution ==\n"
                << "\n"
                << formatValueStatistics( compressionRatios, "" ) << "\n"
                << Histogram<double>{ compressionRatios, 8, "Bytes" }.plot()
                << "\n";
        }
    }

    if ( features.contains( AnalyzeFeature::STREAM_INFO ) && ( streamCount > 1 ) ) {
        std::cout
        << "\n== Compressed Stream Sizes for " << encodedStreamSizes.size() << " streams ==\n"
        << "\n"
        << formatValueStatistics( encodedStreamSizes, "Bytes" ) << "\n"
        << Histogram<uintmax_t>{ encodedStreamSizes, 8, "Bytes" }.plot()
        << "\n"
        << "\n== Decompressed Stream Sizes for " << decodedStreamSizes.size() << " streams ==\n"
        << "\n"
        << formatValueStatistics( decodedStreamSizes, "Bytes" ) << "\n"
        << Histogram<uintmax_t>{ decodedStreamSizes, 8, "Bytes" }.plot()
        << "\n";
    }

    if ( features.contains( AnalyzeFeature::BLOCK_STATS ) ) {
        std::cout << "== Deflate Block Compression Types ==\n\n";
        for ( const auto& [compressionType, count] : compressionTypes ) {
            std::cout << std::setw( 10 ) << toString( compressionType ) << " : " << count << "\n";
        }
    }

    std::cout << std::endl;

    return checksumError.value_or( Error::NONE );
}
}  // namespace rapidgzip::deflate
