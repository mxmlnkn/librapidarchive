#include <iostream>
#include <limits>

#include <core/FileRanges.hpp>
#include <core/TestHelpers.hpp>


using namespace rapidgzip;

using FileRanges = std::vector<FileRange>;


void
testFileRanges()
{
    REQUIRE_EQUAL( parseFileRanges( "" ), FileRanges{} );
    REQUIRE_EQUAL( parseFileRanges( "  " ), FileRanges{} );
    REQUIRE_EQUAL( parseFileRanges( "1@0" ), ( FileRanges{ FileRange{ .offset = 0, .size = 1 } } ) );
    REQUIRE_EQUAL( parseFileRanges( "1B@0" ), ( FileRanges{ FileRange{ .offset = 0, .size = 1 } } ) );
    REQUIRE_EQUAL( parseFileRanges( "1 B@0" ), ( FileRanges{ FileRange{ .offset = 0, .size = 1 } } ) );
    REQUIRE_EQUAL( parseFileRanges( "1 kB@ 2 kiB" ), ( FileRanges{ FileRange{ .offset = 2048, .size = 1000 } } ) );
    REQUIRE_EQUAL( parseFileRanges( "1 MB@ 2 MiB" ),
                   ( FileRanges{ FileRange{ .offset = 2ULL << 20U, .size = 1000'000 } } ) );
    REQUIRE_EQUAL( parseFileRanges( "1 GB@ 2 GiB" ),
                   ( FileRanges{ FileRange{ .offset = 2ULL << 30U, .size = 1000'000'000 } } ) );
    REQUIRE_EQUAL( parseFileRanges( "1k@2ki" ), ( FileRanges{ FileRange{ .offset = 2048, .size = 1000 } } ) );
    REQUIRE_EQUAL( parseFileRanges( "1M@2Mi" ),
                   ( FileRanges{ FileRange{ .offset = 2ULL << 20U, .size = 1000'000 } } ) );
    REQUIRE_EQUAL( parseFileRanges( "1G@2Gi" ),
                   ( FileRanges{ FileRange{ .offset = 2ULL << 30U, .size = 1000'000'000 } } ) );
    REQUIRE_EQUAL( parseFileRanges( "  1  @  0  " ), ( FileRanges{ FileRange{ .offset = 0, .size = 1 } } ) );
    REQUIRE_EQUAL( parseFileRanges( " ,, 1  @  4  , 2@3 " ),
                   ( FileRanges{ FileRange{ .offset = 4, .size = 1 }, FileRange{ .offset = 3, .size = 2 } } ) );
    REQUIRE_EQUAL( parseFileRanges( "1L@2" ),
                   ( FileRanges{ FileRange{ .offset = 2, .size = 1, .offsetIsLine = false, .sizeIsLine = true } } ) );
    REQUIRE_EQUAL( parseFileRanges( "1@2KiL" ),
                   ( FileRanges{ FileRange{ .offset = 2048, .size = 1, .offsetIsLine = true,
                                            .sizeIsLine = false } } ) );
    /* The infinity branch must not inherit the line flag from the previous tuple. */
    REQUIRE_EQUAL( parseFileRanges( "1L@0,inf@2" ),
                   ( FileRanges{ FileRange{ .offset = 0, .size = 1, .offsetIsLine = false, .sizeIsLine = true },
                                 FileRange{ .offset = 2, .size = std::numeric_limits<uint64_t>::max(),
                                            .offsetIsLine = false, .sizeIsLine = false } } ) );
    REQUIRE_THROWS( parseFileRanges( "a" ) );
    /* The unit factor may not wrap the parsed value. */
    REQUIRE_THROWS( parseFileRanges( "1000000000EiB@0" ) );
}


int
main()
{
    testFileRanges();

    std::cout << "Tests successful: " << ( gnTests - gnTestErrors ) << " / " << gnTests << "\n";

    return gnTestErrors == 0 ? 0 : 1;
}
