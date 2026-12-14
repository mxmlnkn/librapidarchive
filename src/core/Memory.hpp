#pragma once

#include <cstdint>
#include <ostream>

#if defined(_WIN32)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
    #include <psapi.h>
#else
    #include <sys/resource.h>
#endif

#if defined(__linux__)
    #include <features.h>
    #if defined(__GLIBC__)
        #include <malloc.h>
        #define RAPIDGZIP_HAS_MALLOC_TRIM
    #endif
#elif defined(_WIN32)
    #include <malloc.h>
    #define RAPIDGZIP_HAS_HEAPMIN
#elif defined(__APPLE__)
    #include <malloc/malloc.h>
    /* <mach/vm_param.h>, included by <malloc/malloc.h>, defines BYTE_SIZE as a macro, which collides with
     * rapidgzip::BYTE_SIZE in gzip/definitions.hpp. */
    #ifdef BYTE_SIZE
        #undef BYTE_SIZE
    #endif
    #define RAPIDGZIP_HAS_MALLOC_ZONE_PRESSURE_RELIEF
#endif

#ifdef LIBRAPIDARCHIVE_WITH_RPMALLOC
    #include <rpmalloc.h>
#endif


namespace rapidgzip
{
/**
 * Returns free heap pages to the OS. Allocators keep freed pages for reuse, which makes long-running processes
 * appear to retain the peak memory usage of a large decompression even after all readers have been closed.
 * This only releases pages that are not in use anymore and is therefore safe to call with other readers alive.
 */
/**
 * Prints process-wide peak memory and, if rpmalloc is enabled, its global allocator statistics.
 * This uses getrusage()/GetProcessMemoryInfo() instead of reading /proc or another filesystem path so it
 * also works under the Landlock sandbox. rpmalloc's counters are only meaningful when the build was
 * configured with -DENABLE_RPMALLOC_STATISTICS=ON.
 */
inline void
printMemoryStatistics( std::ostream& out )
{
    /* Peak resident set size. Linux reports KiB and macOS reports bytes in ru_maxrss. */
#if defined( _WIN32 )
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if ( GetProcessMemoryInfo( GetCurrentProcess(),
                               reinterpret_cast<PROCESS_MEMORY_COUNTERS*>( &counters ),
                               sizeof( counters ) ) ) {
        out << "Peak resident size : " << counters.PeakWorkingSetSize << " B\n";
    }
#else
    rusage usage{};
    if ( getrusage( RUSAGE_SELF, &usage ) == 0 ) {
    #if defined( __APPLE__ )
        const auto peakRss = static_cast<uint64_t>( usage.ru_maxrss );
    #else
        const auto peakRss = static_cast<uint64_t>( usage.ru_maxrss ) * 1024U;
    #endif
        out << "Peak resident size : " << peakRss << " B\n";
    }
#endif

#if defined(LIBRAPIDARCHIVE_WITH_RPMALLOC) && defined(LIBRAPIDARCHIVE_RPMALLOC_STATISTICS)
    rpmalloc_global_statistics_t statistics{};
    rpmalloc_global_statistics( &statistics );
    out << "rpmalloc\n";
    out << "    mapped           : " << statistics.mapped << " B\n";
    out << "    mapped peak      : " << statistics.mapped_peak << " B\n";
    out << "    active           : " << statistics.active << " B\n";
    out << "    active peak      : " << statistics.active_peak << " B\n";
    out << "    huge alloc peak  : " << statistics.huge_alloc_peak << " B\n";
    out << "    heap count       : " << statistics.heap_count << "\n";
#endif
}

inline void
releaseUnusedMemory()
{
#ifdef LIBRAPIDARCHIVE_WITH_RPMALLOC
    rpmalloc_thread_collect();
#endif
#if defined(RAPIDGZIP_HAS_MALLOC_TRIM)
    malloc_trim( 0 );
#elif defined(RAPIDGZIP_HAS_HEAPMIN)
    _heapmin();
#elif defined(RAPIDGZIP_HAS_MALLOC_ZONE_PRESSURE_RELIEF)
    malloc_zone_pressure_relief( nullptr, 0 );
#endif
}
}  // namespace rapidgzip
