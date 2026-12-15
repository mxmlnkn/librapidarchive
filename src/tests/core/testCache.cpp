#include <iostream>
#include <string>

#include <core/Cache.hpp>
#include <core/TestHelpers.hpp>


using namespace rapidgzip;


void
testCacheReinsertion()
{
    Cache<size_t, double> cache( /* capacity */ 2 );

    cache.insert( 2, 4.0 );
    cache.insert( 1, 1.0 );
    /* Replacing an existing key's value (buffers with markers replaced) should not trigger evictions. */
    cache.insert( 1, 2.0 );

    /** Unused entries are those that got evicted without them being accessed first. */
    REQUIRE_EQUAL( cache.statistics().unusedEntries, 0U );
}


void
testCacheClearResetsStrategy()
{
    Cache<size_t, double> cache( /* capacity */ 1 );
    cache.insert( 10, 1.0 );
    cache.clear();
    cache.insert( 20, 2.0 );

    /* The cleared key must not remain in the eviction strategy, otherwise it would be reported as the next
     * eviction although it is not in the cache anymore. */
    REQUIRE( cache.cacheStrategy().nextEviction() == std::optional<size_t>{ 20 } );
}


void
testCacheNextEvictionWithHypotheticalKey()
{
    Cache<size_t, double> cache( /* capacity */ 1 );
    cache.insert( 1, 1.0 );

    /* Replacing an existing key does not need an eviction. */
    REQUIRE( !cache.nextEviction( std::optional<size_t>{ 1 } ).has_value() );
    /* Inserting a new key into a full cache evicts the least recently used entry. */
    REQUIRE( cache.nextEviction( std::optional<size_t>{ 2 } ) == std::optional<size_t>{ 1 } );
    REQUIRE( cache.nextEviction() == std::optional<size_t>{ 1 } );

    Cache<size_t, double> notFull( /* capacity */ 2 );
    notFull.insert( 10, 1.0 );
    REQUIRE( !notFull.nextEviction( std::optional<size_t>{ 20 } ).has_value() );
}


void
testCachePreservesEvictionKey()
{
    /* Moving the key into the usage map must not leave a moved-from key in the eviction order. */
    Cache<std::string, double> cache( /* capacity */ 1 );
    cache.insert( "key", 1.0 );
    REQUIRE( cache.nextEviction() == std::optional<std::string>{ "key" } );

    cache.insert( "other", 2.0 );
    REQUIRE( cache.test( "other" ) );
    REQUIRE( !cache.test( "key" ) );
    REQUIRE( cache.nextEviction() == std::optional<std::string>{ "other" } );
}


int
main()
{
    testCacheReinsertion();
    testCacheClearResetsStrategy();
    testCacheNextEvictionWithHypotheticalKey();
    testCachePreservesEvictionKey();

    std::cout << "Tests successful: " << ( gnTests - gnTestErrors ) << " / " << gnTests << "\n";

    return gnTestErrors == 0 ? 0 : 1;
}
