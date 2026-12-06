#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>


namespace rapidgzip
{
/**
 * Tracks the compression ratio of recently processed chunks and decides when the adaptive chunk schedule
 * should be updated. This is deliberately separate from GzipChunkFetcher::Statistics because it drives
 * behavior instead of reporting it.
 *
 * A preemptive stop means the decoded size was capped, so the measured ratio is only a lower bound for the
 * true ratio of that range. Keep it until the next evaluation so that a single stop cannot be hidden by later
 * chunks with a lower ratio, but clear it afterwards so that a high-ratio range cannot pin the spacing.
 */
class CompressionRatioTracker
{
public:
    struct Sample
    {
        uint64_t encodedSizeInBits{ 0 };
        uint64_t decodedSizeInBytes{ 0 };
        bool stoppedPreemptively{ false };
    };

public:
    explicit
    CompressionRatioTracker( size_t windowSize ) :
        m_windowSize( std::max<size_t>( 1, windowSize ) )
    {}

    void
    record( const Sample& sample )
    {
        ++m_chunksSinceUpdate;
        if ( ( sample.encodedSizeInBits == 0 ) || ( sample.decodedSizeInBytes == 0 ) ) {
            return;
        }

        m_recentChunks.emplace_back( sample.encodedSizeInBits, sample.decodedSizeInBytes );
        m_recentEncodedSizeInBits += sample.encodedSizeInBits;
        m_recentDecodedSizeInBytes += sample.decodedSizeInBytes;

        if ( sample.stoppedPreemptively ) {
            m_sawPreemptiveStop = true;
            m_preemptiveRatioLowerBound =
                std::max( m_preemptiveRatioLowerBound,
                          static_cast<double>( sample.decodedSizeInBytes ) * 8.0
                          / static_cast<double>( sample.encodedSizeInBits ) );
        }

        while ( m_recentChunks.size() > m_windowSize ) {
            const auto [encodedSizeInBits, decodedSizeInBytes] = m_recentChunks.front();
            m_recentChunks.pop_front();
            m_recentEncodedSizeInBits -= encodedSizeInBits;
            m_recentDecodedSizeInBytes -= decodedSizeInBytes;
        }
    }

    /**
     * Wait one full window between updates so that an update is based on fresh data. A preemptive stop
     * bypasses the wait because the current spacing is known to be too large.
     */
    [[nodiscard]] bool
    shouldUpdate() const noexcept
    {
        return m_sawPreemptiveStop
               || ( ( m_recentChunks.size() >= m_windowSize ) && ( m_chunksSinceUpdate >= m_windowSize ) );
    }

    /** @return The measured window ratio or a lower bound from a preemptive stop, whichever is larger. */
    [[nodiscard]] double
    ratio() const noexcept
    {
        if ( m_recentEncodedSizeInBits == 0 ) {
            return m_preemptiveRatioLowerBound;
        }
        const auto measuredRatio = static_cast<double>( m_recentDecodedSizeInBytes ) * 8.0
                                   / static_cast<double>( m_recentEncodedSizeInBits );
        return std::max( measuredRatio, m_preemptiveRatioLowerBound );
    }

    [[nodiscard]] bool
    sawPreemptiveStop() const noexcept
    {
        return m_sawPreemptiveStop;
    }

    /**
     * Call after a scheduling decision. Resets the preemptive lower bound so that a single high-ratio range
     * cannot pin the spacing forever when the rest of the file has a much lower ratio.
     */
    void
    onUpdate() noexcept
    {
        m_sawPreemptiveStop = false;
        m_chunksSinceUpdate = 0;
        m_preemptiveRatioLowerBound = 0;
    }

private:
    const size_t m_windowSize;

    std::deque<std::pair</* encoded size in bits */ uint64_t, /* decoded size in bytes */ uint64_t> > m_recentChunks;
    uint64_t m_recentEncodedSizeInBits{ 0 };
    uint64_t m_recentDecodedSizeInBytes{ 0 };

    size_t m_chunksSinceUpdate{ 0 };
    double m_preemptiveRatioLowerBound{ 0 };
    bool m_sawPreemptiveStop{ false };
};
}  // namespace rapidgzip
