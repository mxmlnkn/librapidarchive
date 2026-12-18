#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <utility>

#include <indexed_bzip2/bzip2.hpp>
#include <filereader/FileReader.hpp>
#include <filereader/Shared.hpp>
#include <rapidgzip/blockfinder/Bgzf.hpp>
#include <rapidgzip/gzip/deflate.hpp>
#include <rapidgzip/gzip/gzip.hpp>


namespace rapidgzip
{
[[nodiscard]] inline std::string
formatFileTypeDetectionError( const Error gzipHeaderError )
{
    std::string message = "Failed to detect a valid file format.";
    if ( gzipHeaderError != Error::NONE ) {
        message += " Gzip header error: ";
        message += toString( gzipHeaderError );
    }
    return message;
}


[[nodiscard]] inline std::optional<std::pair<FileType, /* offset */ size_t> >
determineFileTypeAndOffset( const UniqueFileReader& fileReader,
                            Error* const            gzipHeaderError = nullptr )
{
    if ( !fileReader ) {
        return std::nullopt;
    }

    /* The first deflate block offset is easily found by reading over the gzip header.
     * The correctness and existence of this first block is a required initial condition for the algorithm. */
    gzip::BitReader bitReader{ fileReader->clone() };
    const auto gzipError = gzip::readHeader( bitReader, /* maxCapturedFieldSize */ 0 ).second;
    if ( gzipHeaderError != nullptr ) {
        *gzipHeaderError = gzipError;
    }
    if ( gzipError == Error::NONE ) {
        return std::make_pair( blockfinder::Bgzf::isBgzfFile( fileReader ) ? FileType::BGZF : FileType::GZIP,
                               bitReader.tell() );
    }

    /** Try reading zlib header */
    bitReader.seek( 0 );
    const auto [zlibHeader, zlibError] = zlib::readHeader( bitReader );
    if ( zlibError == Error::NONE ) {
        return std::make_pair( FileType::ZLIB, bitReader.tell() );
    }

    /** Try reading bzip2 header */
    bzip2::BitReader bzip2BitReader{ fileReader->clone() };
    try {
        bzip2::readBzip2Header( bzip2BitReader );
        return std::make_pair( FileType::BZIP2, bzip2BitReader.tell() );
    } catch ( const std::exception& ) {
        /* Ignore header errors and EOF here. */
    }

    /* Try deflate last because it has the least redundancy. In the worst case, for fixed Huffman blocks,
     * it checks only 1 bit! */
    bitReader.seek( 0 );
    const auto blockHolder = std::make_unique<deflate::Block<> >();
    auto& block = *blockHolder;
    if ( block.readHeader( bitReader ) == Error::NONE ) {
        return std::make_pair( FileType::DEFLATE, 0 );
    }

    return std::nullopt;
}


#ifdef WITH_PYTHON_SUPPORT
[[nodiscard]] std::string
determineFileTypeAsString( PyObject* pythonObject )
{
    const auto detectedType = determineFileTypeAndOffset(
        ensureSharedFileReader( std::make_unique<PythonFileReader>( pythonObject ) ) );
    return toString( detectedType ? detectedType->first : FileType::NONE );
}
#endif
}  // namespace rapidgzip
