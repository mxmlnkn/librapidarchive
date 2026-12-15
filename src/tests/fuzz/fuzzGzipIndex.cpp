#include <cstddef>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <vector>

#include <filereader/BufferView.hpp>
#include <rapidgzip/IndexFileFormat.hpp>
#include <rapidgzip/gzip/BgzfCompressor.hpp>

__AFL_FUZZ_INIT();


namespace
{
/** A valid empty BGZF archive, i.e. only the EOF marker, so that the BGZF index parser has a real archive. */
const std::vector<char> EMPTY_BGZF_ARCHIVE{
    rapidgzip::BGZF::END_OF_FILE_BLOCK.begin(), rapidgzip::BGZF::END_OF_FILE_BLOCK.end()
};

/** A large synthetic archive size so that gztool index checkpoints pass the compressed-offset bounds. */
const std::vector<char> LARGE_SYNTHETIC_ARCHIVE( 1U << 20U, '\0' );
}


int
main()
{
    __AFL_INIT();

    const auto* const fuzzBuffer = __AFL_FUZZ_TESTCASE_BUF;
    while ( __AFL_LOOP( 10000 ) ) {
        const auto inputSize = static_cast<size_t>( __AFL_FUZZ_TESTCASE_LEN );
        if ( inputSize < 4 ) {
            continue;
        }

        /* Use a fresh, size-exact allocation for every iteration because ASan only reports reads past the
         * allocation, not past the vector size. A reused vector keeps the capacity of the largest previous
         * test case and would hide such over-reads. */
        const std::vector<char> input( fuzzBuffer, fuzzBuffer + inputSize );

        try {
            /* Without an archive, only the indexed_gzip parser runs: the BGZF and gztool parsers need an
             * archive size and throw before reading the fuzzer-controlled bytes. Use both an empty BGZF
             * archive and a large synthetic archive so that all three index formats see coverage. */
            (void)rapidgzip::readGzipIndex(
                std::make_unique<rapidgzip::BufferViewFileReader>( input ) );
            (void)rapidgzip::readGzipIndex(
                std::make_unique<rapidgzip::BufferViewFileReader>( input ),
                std::make_unique<rapidgzip::BufferViewFileReader>( EMPTY_BGZF_ARCHIVE ) );
            (void)rapidgzip::readGzipIndex(
                std::make_unique<rapidgzip::BufferViewFileReader>( input ),
                std::make_unique<rapidgzip::BufferViewFileReader>( LARGE_SYNTHETIC_ARCHIVE ) );
        } catch ( const std::bad_alloc& ) {
            std::abort();
        } catch ( const std::length_error& ) {
            std::abort();
        } catch ( ... ) {
            /* Unknown index variants must fail with descriptive exceptions. */
        }
    }

    return 0;
}
