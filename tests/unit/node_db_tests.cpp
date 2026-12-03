#include "node/db.hpp"

#include "test_require.hpp"
#include <filesystem>

using namespace q512;

int main()
{
    const std::string path =
        "test-node-db";

    std::filesystem::remove_all(path);

    const BlockHash block_hash{
        0x01, 0x02, 0x03, 0x04,
        0x05, 0x06, 0x07, 0x08,
        0x09, 0x0a, 0x0b, 0x0c,
        0x0d, 0x0e, 0x0f, 0x10,
        0x11, 0x12, 0x13, 0x14,
        0x15, 0x16, 0x17, 0x18,
        0x19, 0x1a, 0x1b, 0x1c,
        0x1d, 0x1e, 0x1f, 0x20
    };

    const Bytes block{
        0xaa, 0xbb, 0xcc, 0xdd,
        0x11, 0x22, 0x33, 0x44
    };

    /*
     * First process lifetime:
     *
     * Persist block + tip atomically.
     */
    {
        NodeDB db;

        Q512_REQUIRE(db.Open(path));
        Q512_REQUIRE(db.IsOpen());

        Q512_REQUIRE(
            db.PutBlockAndTip(
                block_hash,
                block));

        Q512_REQUIRE(
            db.HasBlock(
                block_hash));

        Bytes loaded;

        Q512_REQUIRE(
            db.GetBlock(
                block_hash,
                loaded));

        Q512_REQUIRE(
            loaded == block);

        BlockHash tip{};

        Q512_REQUIRE(
            db.GetTip(
                tip) == q512::DbReadResult::Found);

        Q512_REQUIRE(
            tip == block_hash);

        db.Close();

        Q512_REQUIRE(
            !db.IsOpen());
    }

    /*
     * Second process lifetime:
     *
     * Reopen the same LMDB environment and verify that both
     * the block and active tip survived shutdown.
     */
    {
        NodeDB db;

        Q512_REQUIRE(
            db.Open(path));

        Q512_REQUIRE(
            db.IsOpen());

        Q512_REQUIRE(
            db.HasBlock(
                block_hash));

        Bytes loaded;

        Q512_REQUIRE(
            db.GetBlock(
                block_hash,
                loaded));

        Q512_REQUIRE(
            loaded == block);

        BlockHash tip{};

        Q512_REQUIRE(
            db.GetTip(
                tip) == q512::DbReadResult::Found);

        Q512_REQUIRE(
            tip == block_hash);

        db.Close();
    }

    std::filesystem::remove_all(path);

    return 0;
}
