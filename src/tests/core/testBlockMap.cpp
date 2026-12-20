#include <iostream>
#include <stdexcept>

#include <core/common.hpp>
#include <core/BlockMap.hpp>
#include <core/TestHelpers.hpp>


using namespace rapidgzip;


void
testFinalizeEmptyMap()
{
    BlockMap blockMap;
    REQUIRE( blockMap.empty() );
    REQUIRE_EQUAL( blockMap.dataBlockCount(), 0UZ );

    blockMap.finalize();
    REQUIRE( blockMap.finalized() );
    REQUIRE_EQUAL( blockMap.dataBlockCount(), 0UZ );
    const auto offsets = blockMap.blockOffsets();
    REQUIRE_EQUAL( offsets.size(), 1UZ );
    REQUIRE_EQUAL( offsets.begin()->first, 0UZ );
    REQUIRE_EQUAL( offsets.begin()->second, 0UZ );
}


void
testEmptyImportedOffsetsAreRejected()
{
    BlockMap blockMap;
    bool threw{ false };
    try {
        blockMap.setBlockOffsets( {} );
    } catch ( const std::invalid_argument& ) {
        threw = true;
    }
    REQUIRE( threw );
}


void
testPushAndFinalize()
{
    BlockMap blockMap;
    REQUIRE_EQUAL( blockMap.push( 32, 800, 1000 ), 0UZ );
    REQUIRE_EQUAL( blockMap.push( 832, 800, 0 ), 1000UZ );
    REQUIRE_EQUAL( blockMap.dataBlockCount(), 1UZ );

    blockMap.finalize();
    REQUIRE( blockMap.finalized() );
    /* finalize() appends the implied end sentinel so that the last real block's size is known. */
    REQUIRE_EQUAL( blockMap.dataBlockCount(), 1UZ );
    const auto offsets = blockMap.blockOffsets();
    REQUIRE_EQUAL( offsets.size(), 3UZ );
}


int
main()
{
    testFinalizeEmptyMap();
    testEmptyImportedOffsetsAreRejected();
    testPushAndFinalize();

    std::cout << "Tests successful: " << ( gnTests - gnTestErrors ) << " / " << gnTests << "\n";
    return gnTestErrors == 0 ? 0 : 1;
}
