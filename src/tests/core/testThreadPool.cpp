#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include <core/common.hpp>
#include <core/TestHelpers.hpp>
#include <core/ThreadPool.hpp>


using namespace rapidgzip;


/**
 * Starts a thread pool with @p nThreads and submits @p nTasks tasks waiting for a fixed time.
 * The total time to finish is then compared to a prediction.
 * Because the threads do non-busy wait, the hardware concurrency is not a limiting factor for this test!
 */
void
testThreadPool( unsigned int nThreads,
                unsigned int nTasks )
{
    ThreadPool threadPool( nThreads );

    const auto t0 = std::chrono::high_resolution_clock::now();

    const auto secondsToWait = 0.01;
    std::vector<std::future<unsigned int> > checksums;
    for ( unsigned int i = 0; i < nTasks; ++i ) {
        checksums.emplace_back(
            threadPool.submit(
                [i, secondsToWait] () {
                    std::this_thread::sleep_for( std::chrono::milliseconds( int( secondsToWait * 1000 ) ) );
                    return 1U << i;
                }
        ) );
    }

    for ( auto& checksum : checksums ) {
        std::cout << "Checksum: " << checksum.get() << "\n";
    }
    const auto t1 = std::chrono::high_resolution_clock::now();
    const auto durationMeasured = std::chrono::duration<double>( t1 - t0 ).count();
    const auto durationPredicted = secondsToWait * ceilDiv( nTasks, nThreads );

    std::cerr << "Checksums with thread pool took " << durationMeasured << "s "
              << "(predicted: " << durationPredicted << "s)\n";
    /* This timing test is too unstable as it fails when running with TSAN or valgrind, which slow down execution! */
    //assert( ( durationMeasured - durationPredicted ) / durationPredicted < 1.0 );
}


/**
 * The old spawn condition only looked at whether a worker was idle at the submit instant. A burst of
 * two submits made while the single worker was idle therefore never spawned the second worker and the
 * tasks ran one after the other. The pool must size itself for the queued tasks, not for the submit
 * pattern.
 */
void
testBurstWhileIdleSpawnsWorker()
{
    ThreadPool threadPool( 2 );

    /* Create exactly one worker and give it time to fall back to sleep. */
    auto warmup = threadPool.submit( [] () { return std::this_thread::get_id(); } );
    warmup.get();
    std::this_thread::sleep_for( std::chrono::milliseconds( 50 ) );

    auto first = threadPool.submit(
        [] () {
            std::this_thread::sleep_for( std::chrono::milliseconds( 100 ) );
            return std::this_thread::get_id();
        } );
    auto second = threadPool.submit(
        [] () {
            std::this_thread::sleep_for( std::chrono::milliseconds( 100 ) );
            return std::this_thread::get_id();
        } );

    REQUIRE( first.get() != second.get() );
}


void
testCompletionNotification()
{
    ThreadPool threadPool( 2 );
    auto observed = threadPool.completedTaskCount();
    auto future = threadPool.submit( [] () { return 42; } );
    REQUIRE( threadPool.waitForAnyCompletion( observed, std::chrono::seconds( 5 ) ) );
    REQUIRE_EQUAL( future.get(), 42 );
    REQUIRE( observed >= 1 );

    const auto beforeTimeout = threadPool.completedTaskCount();
    observed = beforeTimeout;
    REQUIRE( !threadPool.waitForAnyCompletion( observed, std::chrono::milliseconds( 20 ) ) );
    REQUIRE_EQUAL( observed, beforeTimeout );

    /* stop() must wake a waiter even if no task completes. */
    ThreadPool stoppedPool( 1 );
    auto stoppedObserved = stoppedPool.completedTaskCount();
    std::atomic<bool> stoppedWakeup{ false };
    std::thread waiter( [&] () {
                            stoppedWakeup = stoppedPool.waitForAnyCompletion( stoppedObserved,
                                                                              std::chrono::seconds( 10 ) );
                        } );
    std::this_thread::sleep_for( std::chrono::milliseconds( 10 ) );
    stoppedPool.stop();
    waiter.join();
    REQUIRE( stoppedWakeup );
}


void
testStopDiscardsQueuedTasks()
{
    ThreadPool pool( 1 );
    std::mutex mutex;
    std::condition_variable condition;
    bool started = false;
    bool release = false;

    auto blocking = pool.submit(
        [&] () {
            std::unique_lock lock( mutex );
            started = true;
            condition.notify_all();
            condition.wait( lock, [&] () { return release; } );
            return 1;
        } );
    {
        std::unique_lock lock( mutex );
        condition.wait( lock, [&] () { return started; } );
    }

    auto captured = std::make_shared<int>( 42 );
    std::weak_ptr<int> weakCaptured = captured;
    auto executedDoomedTask = std::make_shared<std::atomic<bool> >( false );
    auto doomed = pool.submit(
        [captured, executedDoomedTask] () {
            executedDoomedTask->store( true );
            return *captured;
        } );
    captured.reset();

    auto observed = pool.completedTaskCount();
    std::thread stopper( [&] () { pool.stop(); } );
    REQUIRE( pool.waitForAnyCompletion( observed, std::chrono::seconds( 5 ) ) );
    REQUIRE_EQUAL( pool.unprocessedTasksCount(), size_t( 0 ) );

    {
        const std::lock_guard lock( mutex );
        release = true;
    }
    condition.notify_all();
    stopper.join();
    REQUIRE_EQUAL( blocking.get(), 1 );

    bool brokenPromise = false;
    try {
        (void)doomed.get();
    } catch ( const std::future_error& ) {
        brokenPromise = true;
    }
    REQUIRE( brokenPromise );
    /* The future keeps the packaged task's shared state alive until it is released. */
    doomed = {};
    REQUIRE( weakCaptured.expired() );

    auto restarted = pool.submit( [] () { return 7; } );
    REQUIRE_EQUAL( restarted.get(), 7 );
    REQUIRE( !executedDoomedTask->load() );
}


int
main()
{
    testThreadPool( 1, 1 );
    testThreadPool( 1, 2 );
    testThreadPool( 2, 1 );
    testThreadPool( 2, 2 );
    testThreadPool( 2, 3 );
    testThreadPool( 2, 6 );
    testThreadPool( 16, 16 );
    testThreadPool( 16, 17 );
    testBurstWhileIdleSpawnsWorker();
    testCompletionNotification();
    testStopDiscardsQueuedTasks();

    return 0;
}
