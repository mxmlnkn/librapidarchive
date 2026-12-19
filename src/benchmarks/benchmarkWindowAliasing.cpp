/**
 * @file Microbenchmarks for the sparse-window helper loops that write through an element or proxy
 *       reference while reading the container's size().
 *
 * These functions are too small to show up in benchmarkGzipDecode. This benchmark isolates
 * deflate::markUsedWindowSymbols and DecodedData::getWindowAt so that the effect of hoisting
 * size()/data() can be measured directly.
 *
 * cmake --build . --target benchmarkWindowAliasing &&
 * taskset -c 6 src/benchmarks/benchmarkWindowAliasing
 */

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <random>
#include <span>
#include <vector>

#include <core/common.hpp>
#include <rapidgzip/ChunkData.hpp>
#include <rapidgzip/DecodedData.hpp>
#include <rapidgzip/gzip/deflate.hpp>


using namespace rapidgzip;


namespace
{
struct Backreference
{
    uint16_t distance;
    uint16_t length;
};


[[gnu::noinline]] void
callMarkUsedWindowSymbols( std::vector<bool>&                window,
                           const std::vector<Backreference>& backreferences,
                           const size_t                      nBytesRead )
{
    deflate::markUsedWindowSymbols( window, backreferences, nBytesRead );
}


[[gnu::noinline]] size_t
callGetWindowAt( const deflate::DecodedData&             decodedData,
                 const deflate::DecodedData::WindowView& previousWindow,
                 const size_t                            skipBytes )
{
    const auto window = decodedData.getWindowAt( previousWindow, skipBytes );
    return window[skipBytes % window.size()] + window.size();
}


template<typename Function>
[[nodiscard]] double
measureMedianMicroseconds( Function&&   function,
                           const size_t iterations )
{
    function();  // warm up

    std::vector<double> durations;
    for ( size_t round = 0; round < 5; ++round ) {
        const auto start = std::chrono::steady_clock::now();
        for ( size_t i = 0; i < iterations; ++i ) {
            function();
        }
        const auto stop = std::chrono::steady_clock::now();
        durations.push_back( std::chrono::duration<double, std::micro>( stop - start ).count() / iterations );
    }
    std::sort( durations.begin(), durations.end() );
    return durations[durations.size() / 2];
}


[[nodiscard]] std::vector<Backreference>
createBackreferences()
{
    std::mt19937_64 randomEngine( 42 );
    /* Distances near the full window make the marking loop run for the full reference length. */
    std::uniform_int_distribution<uint16_t> distance( deflate::MAX_WINDOW_SIZE / 2, deflate::MAX_WINDOW_SIZE );
    std::uniform_int_distribution<uint16_t> length( 3, 258 );

    std::vector<Backreference> result;
    result.reserve( 500 );
    for ( size_t i = 0; i < 500; ++i ) {
        result.push_back( { distance( randomEngine ), length( randomEngine ) } );
    }
    return result;
}
}  // namespace


int
main()
{
    std::cout << "markUsedWindowSymbols\n";
    {
        std::vector<bool> window( deflate::MAX_WINDOW_SIZE, false );
        const auto backreferences = createBackreferences();
        const auto microseconds = measureMedianMicroseconds(
            [&window, &backreferences] () { callMarkUsedWindowSymbols( window, backreferences, 0 ); },
            2000 );
        const auto markedBytes = std::count( window.begin(), window.end(), true );
        std::cout << "    window=" << deflate::MAX_WINDOW_SIZE << " B, references=" << backreferences.size()
                  << ", marked=" << markedBytes << ", time=" << microseconds << " us/call\n";
    }

    const std::vector<uint8_t> previousWindow( deflate::MAX_WINDOW_SIZE, 0x5A );

    std::cout << "DecodedData::getWindowAt (previous window)\n";
    {
        deflate::DecodedData decodedData;
        const auto microseconds = measureMedianMicroseconds(
            [&decodedData, &previousWindow] ()
            {
                (void)callGetWindowAt( decodedData, previousWindow, 0 );
            },
            2000 );
        std::cout << "    time=" << microseconds << " us/call, "
                  << deflate::MAX_WINDOW_SIZE / 1e6 / ( microseconds / 1e6 ) << " MB/s\n";
    }

    std::cout << "DecodedData::getWindowAt (data)\n";
    {
        deflate::DecodedData decodedData;
        deflate::DecodedDataView view;
        std::vector<uint8_t> data( 2 * deflate::MAX_WINDOW_SIZE );
        for ( size_t i = 0; i < data.size(); ++i ) {
            data[i] = static_cast<uint8_t>( i );
        }
        view.data[0] = std::span<const uint8_t>( data );
        decodedData.append( view );

        const auto microseconds = measureMedianMicroseconds(
            [&decodedData, &previousWindow] ()
            {
                (void)callGetWindowAt( decodedData, previousWindow, decodedData.size() );
            },
            2000 );
        std::cout << "    time=" << microseconds << " us/call, "
                  << deflate::MAX_WINDOW_SIZE / 1e6 / ( microseconds / 1e6 ) << " MB/s\n";
    }

    std::cout << "DecodedData::getWindowAt (markers)\n";
    {
        deflate::DecodedData decodedData;
        deflate::DecodedDataView view;
        std::vector<uint16_t> markers( 2 * deflate::MAX_WINDOW_SIZE );
        for ( size_t i = 0; i < markers.size(); ++i ) {
            markers[i] = i % 2 == 0
                         ? static_cast<uint16_t>( i % 256 )
                         : static_cast<uint16_t>( deflate::MAX_WINDOW_SIZE + ( i % deflate::MAX_WINDOW_SIZE ) );
        }
        view.dataWithMarkers[0] = std::span<const uint16_t>( markers );
        decodedData.append( view );

        const auto microseconds = measureMedianMicroseconds(
            [&decodedData, &previousWindow] ()
            {
                (void)callGetWindowAt( decodedData, previousWindow, decodedData.size() );
            },
            2000 );
        std::cout << "    time=" << microseconds << " us/call, "
                  << deflate::MAX_WINDOW_SIZE / 1e6 / ( microseconds / 1e6 ) << " MB/s\n";
    }

    std::cout << "ChunkData::applyWindowAndPostProcess + setSubchunks (sparse window)\n";
    {
        ChunkData::Configuration configuration;
        configuration.crc32Enabled = false;
        configuration.windowCompressionType = CompressionType::NONE;
        ChunkData chunkData( configuration );

        deflate::DecodedDataView view;
        std::vector<uint8_t> data( 2 * deflate::MAX_WINDOW_SIZE, 7 );
        view.data[0] = std::span<const uint8_t>( data );
        chunkData.append( view );

        std::vector<bool> usedWindowSymbols( deflate::MAX_WINDOW_SIZE, false );
        for ( size_t i = 0; i < usedWindowSymbols.size(); ++i ) {
            usedWindowSymbols[i] = ( i % 3 ) != 0;
        }
        const ChunkData::Subchunk templateSubchunk = [&] ()
                                                     {
                                                         ChunkData::Subchunk subchunk;
                                                         subchunk.decodedOffset = 0;
                                                         subchunk.decodedSize = data.size();
                                                         subchunk.encodedSize = 1;
                                                         subchunk.usedWindowSymbols = usedWindowSymbols;
                                                         return subchunk;
                                                     }();

        const ChunkData::WindowView window( previousWindow );
        const auto microseconds = measureMedianMicroseconds(
            [&chunkData, &templateSubchunk, &window] ()
            {
                std::vector<ChunkData::Subchunk> subchunks;
                subchunks.push_back( templateSubchunk );
                chunkData.setSubchunks( std::move( subchunks ) );
                chunkData.applyWindowAndPostProcess( window, CompressionType::NONE );
            },
            1000 );
        std::cout << "    time=" << microseconds << " us/call, "
                  << deflate::MAX_WINDOW_SIZE / 1e6 / ( microseconds / 1e6 ) << " MB/s\n";
    }

    return 0;
}


/*
Baseline vs. hoisted size()/data() loops.
Ryzen 3900X, GCC 16.2.0, Release, taskset -c 6.
Each binary reports the median of 5 timing rounds; the table is the median of 7 alternating
baseline/patched process runs.

markUsedWindowSymbols (500 refs, 15'975 marks) : 84.50 us -> 80.53 us (1.05x)
getWindowAt (previous window, 32 KiB)          : 21.39 us ->  1.37 us (15.6x)
getWindowAt (data, 32 KiB)                     : 26.63 us -> 16.66 us (1.60x)
getWindowAt (markers, 32 KiB)                  : 31.15 us -> 25.07 us (1.24x)
ChunkData::applyWindowAndPostProcess + setSubchunks : 50.12 us -> 34.71 us (1.44x)

benchmarkGzipDecode does not resolve these loops because they account for only ~1.5 % of end-to-end time.
The 15.6x speedup happens because that pure contiguous 32 KiB copy can now collapse into a copy/memmove-like loop.
*/
