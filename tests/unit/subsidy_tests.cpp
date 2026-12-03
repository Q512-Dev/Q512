#include "test_require.hpp"

#include "consensus/chain_params.hpp"
#include "consensus/consensus.hpp"
#include "consensus/genesis.hpp"

#include <array>
#include <cstdint>

int main()
{
    const auto& params = q512::MainnetParams();

    Q512_REQUIRE(params.target_spacing == 120);
    Q512_REQUIRE(params.asert_half_life == 4 * 60 * 60);
    Q512_REQUIRE(params.pow_limit_bits ==
        q512::TRIVIAL_REGTEST_POW_BITS);
    Q512_REQUIRE(params.initial_subsidy == 25 * q512::COIN);
    Q512_REQUIRE(params.tail_subsidy == q512::COIN);
    Q512_REQUIRE(params.subsidy_epoch_length == 262800);
    Q512_REQUIRE(params.subsidy_reduction_numerator == 4);
    Q512_REQUIRE(params.subsidy_reduction_denominator == 5);

    constexpr std::array<q512::Amount, 17> expected{{
        2500000000,
        2000000000,
        1600000000,
        1280000000,
        1024000000,
        819200000,
        655360000,
        524288000,
        419430400,
        335544320,
        268435456,
        214748364,
        171798691,
        137438952,
        109951161,
        100000000,
        100000000
    }};

    for (std::uint64_t epoch = 0;
         epoch < expected.size();
         ++epoch) {
        const std::uint64_t first =
            epoch * params.subsidy_epoch_length;

        Q512_REQUIRE(
            q512::BlockSubsidy(first, params) ==
            expected[epoch]);

        if (epoch != 0) {
            Q512_REQUIRE(
                q512::BlockSubsidy(first - 1, params) ==
                expected[epoch - 1]);
        }
    }

    Q512_REQUIRE(
        q512::BlockSubsidy(0, params) ==
        params.initial_subsidy
    );

    Q512_REQUIRE(
        q512::BlockSubsidy(
            100 * params.subsidy_epoch_length,
            params) == params.tail_subsidy);

    struct Projection
    {
        std::uint64_t years;
        std::uint64_t base_units;
    };

    constexpr std::array<Projection, 6> projections{{
        {1, 657000000000000ULL},
        {5, 2208571200000000ULL},
        {10, 2932275810816000ULL},
        {20, 3300819336403200ULL},
        {50, 4089219336403200ULL},
        {100, 5403219336403200ULL}
    }};

    for (const auto& projection : projections) {
        std::uint64_t issuance = 0;
        Q512_REQUIRE(q512::CumulativeBlockSubsidy(
            projection.years * params.subsidy_epoch_length,
            issuance,
            params));
        Q512_REQUIRE(issuance == projection.base_units);
    }

    std::uint64_t five_year_issuance = 0;
    Q512_REQUIRE(q512::CumulativeBlockSubsidy(
        5 * params.subsidy_epoch_length,
        five_year_issuance,
        params));
    Q512_REQUIRE(
        five_year_issuance >
        static_cast<std::uint64_t>(q512::MAX_MONEY));

    std::uint64_t overflow = 1;
    Q512_REQUIRE(!q512::CumulativeBlockSubsidy(
        UINT64_MAX,
        overflow,
        params));
    Q512_REQUIRE(overflow == 0);

    const auto genesis = q512::BuildGenesisBlock(params);
    Q512_REQUIRE(genesis.transactions.size() == 1);
    Q512_REQUIRE(genesis.transactions.front().outputs.size() == 1);
    Q512_REQUIRE(
        genesis.transactions.front().outputs.front().value == 0);
    Q512_REQUIRE(q512::BlockSubsidy(0, params) == 25 * q512::COIN);

    return 0;
}
