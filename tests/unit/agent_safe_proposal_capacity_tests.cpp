#include "test_require.hpp"

#include "crypto/hash.hpp"
#include "wallet/agent_safe_adapter.hpp"

#include <filesystem>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

using namespace q512;

struct Fixture
{
    explicit Fixture(const std::string& suffix)
        : root("/tmp/q512-proposal-capacity-" +
               std::to_string(static_cast<long long>(getpid())) + "-" + suffix),
          adapter(service, {}, [&]() { return now; })
    {
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
        Q512_REQUIRE(wallet.Create(root + "/wallet.q5w", "password"));
        const Hash256 hash = OwnerCommitment(wallet.PublicKey());
        owner.assign(hash.begin(), hash.end());
        Q512_REQUIRE(adapter.CreateSession(
            Capability(WalletCapability::Prepare), 86400, prepare_token));
        Q512_REQUIRE(adapter.CreateSession(
            Capability(WalletCapability::Authorize), 86400, authorize_token));
        Q512_REQUIRE(adapter.CreateSession(
            Capability(WalletCapability::Submit), 86400, submit_token));
        Q512_REQUIRE(adapter.CreateSession(
            Capability(WalletCapability::Read), 86400, read_token));
    }

    ~Fixture()
    {
        wallet.Close();
        std::filesystem::remove_all(root);
    }

    WalletOutput Output(std::uint64_t marker) const
    {
        WalletOutput output;
        for (unsigned i = 0; i < 8; ++i) {
            output.outpoint.txid[i] = static_cast<Byte>(marker >> (i * 8));
        }
        output.output = {100000, owner};
        output.confirmed = true;
        output.spendable = true;
        return output;
    }

    bool Prepare(
        std::uint64_t marker,
        std::uint64_t ttl,
        ManagedProposal& proposal)
    {
        return adapter.Prepare(
            prepare_token,
            {Output(marker)},
            owner,
            100,
            10,
            ttl,
            proposal);
    }

    ProposalStatus Status(const Hash256& id)
    {
        ManagedProposal proposal;
        Q512_REQUIRE(adapter.ReadProposal(read_token, id, proposal));
        return proposal.status;
    }

    ManagedProposal Proposal(const Hash256& id)
    {
        ManagedProposal proposal;
        Q512_REQUIRE(adapter.ReadProposal(read_token, id, proposal));
        return proposal;
    }

    std::string root;
    std::uint64_t now{100};
    Wallet wallet;
    AgentSafeWalletService service{wallet};
    AgentSafeWalletAdapter adapter;
    Bytes owner;
    std::string prepare_token;
    std::string authorize_token;
    std::string submit_token;
    std::string read_token;
};

void TestActiveCapacityAndExpiry()
{
    Fixture fixture("active");
    for (std::uint64_t i = 0; i < AGENT_SAFE_MAX_ACTIVE_PROPOSALS; ++i) {
        ManagedProposal proposal;
        Q512_REQUIRE(fixture.Prepare(i + 1, 10, proposal));
    }
    Q512_REQUIRE(fixture.adapter.GetActiveProposalCount() ==
        AGENT_SAFE_MAX_ACTIVE_PROPOSALS);
    Q512_REQUIRE(fixture.service.GetPendingProposalCount() ==
        AGENT_SAFE_MAX_ACTIVE_PROPOSALS);

    ManagedProposal rejected;
    Q512_REQUIRE(!fixture.Prepare(1000, 10, rejected));
    Q512_REQUIRE(fixture.adapter.GetActiveProposalCount() ==
        AGENT_SAFE_MAX_ACTIVE_PROPOSALS);

    fixture.now += 11;
    Q512_REQUIRE(
        fixture.adapter.CheckAccess(
            fixture.read_token,
            WalletCapability::Read) == AdapterLookupResult::Ok);
    Q512_REQUIRE(fixture.adapter.GetActiveProposalCount() == 0);
    Q512_REQUIRE(fixture.service.GetPendingProposalCount() == 0);
    Q512_REQUIRE(fixture.adapter.GetRetainedTerminalCount() ==
        AGENT_SAFE_MAX_ACTIVE_PROPOSALS);

    ManagedProposal replacement;
    Q512_REQUIRE(fixture.Prepare(1001, 10, replacement));
    Q512_REQUIRE(fixture.adapter.GetActiveProposalCount() == 1);
    Q512_REQUIRE(fixture.service.GetPendingProposalCount() == 1);
}

void TestCancelAndTerminalChurn()
{
    Fixture fixture("churn");

    ManagedProposal cancelled;
    Q512_REQUIRE(fixture.Prepare(1, 10, cancelled));
    Q512_REQUIRE(fixture.adapter.Cancel(
        fixture.prepare_token, cancelled.proposal.id));
    Q512_REQUIRE(fixture.adapter.GetActiveProposalCount() == 0);
    Q512_REQUIRE(fixture.service.GetPendingProposalCount() == 0);
    const ManagedProposal cancelled_status =
        fixture.Proposal(cancelled.proposal.id);
    Q512_REQUIRE(cancelled_status.status == ProposalStatus::Cancelled);
    Q512_REQUIRE(cancelled_status.proposal.canonical_unsigned.empty());

    for (std::uint64_t i = 0; i < 600; ++i) {
        ManagedProposal proposal;
        const std::uint64_t marker = 10000 + i;
        if ((i & 1U) == 0) {
            Q512_REQUIRE(fixture.Prepare(marker, 10, proposal));
            Q512_REQUIRE(fixture.adapter.Cancel(
                fixture.prepare_token, proposal.proposal.id));
        }
        else {
            Q512_REQUIRE(fixture.Prepare(marker, 1, proposal));
            ++fixture.now;
            Q512_REQUIRE(
                fixture.adapter.CheckAccess(
                    fixture.read_token,
                    WalletCapability::Read) == AdapterLookupResult::Ok);
        }
        Q512_REQUIRE(fixture.adapter.GetActiveProposalCount() == 0);
        Q512_REQUIRE(fixture.service.GetPendingProposalCount() == 0);
        Q512_REQUIRE(fixture.adapter.GetRetainedTerminalCount() <=
            AGENT_SAFE_MAX_TERMINAL_TOMBSTONES);
    }
    Q512_REQUIRE(fixture.adapter.GetRetainedTerminalCount() ==
        AGENT_SAFE_MAX_TERMINAL_TOMBSTONES);

    ManagedProposal reusable;
    Q512_REQUIRE(fixture.Prepare(20000, 10, reusable));
    Q512_REQUIRE(fixture.adapter.GetActiveProposalCount() == 1);
}

void TestSameIdAndSubmissionCleanup()
{
    Fixture fixture("identity");
    ManagedProposal proposal;
    Q512_REQUIRE(fixture.Prepare(1, 100, proposal));
    Transaction authorized;
    Q512_REQUIRE(fixture.adapter.Authorize(
        fixture.authorize_token,
        proposal.proposal.id,
        "password",
        authorized,
        RegtestParams()));

    ManagedProposal duplicate;
    Q512_REQUIRE(!fixture.Prepare(1, 100, duplicate));
    Q512_REQUIRE(
        fixture.Status(proposal.proposal.id) == ProposalStatus::Authorized);
    Q512_REQUIRE(fixture.adapter.GetActiveProposalCount() == 1);

    int submissions = 0;
    Q512_REQUIRE(fixture.adapter.Submit(
        fixture.submit_token,
        proposal.proposal.id,
        [&](const Transaction&) {
            ++submissions;
            return NodeSubmissionResult::Accepted;
        }));
    Q512_REQUIRE(submissions == 1);
    Q512_REQUIRE(
        fixture.Status(proposal.proposal.id) == ProposalStatus::Submitted);
    Q512_REQUIRE(fixture.service.GetPendingProposalCount() == 0);
    Q512_REQUIRE(fixture.adapter.GetActiveProposalCount() == 0);
    Q512_REQUIRE(
        fixture.Proposal(proposal.proposal.id).proposal.canonical_unsigned.empty());

    Q512_REQUIRE(!fixture.Prepare(1, 100, duplicate));
    Q512_REQUIRE(
        fixture.Status(proposal.proposal.id) == ProposalStatus::Submitted);
    Q512_REQUIRE(fixture.service.GetPendingProposalCount() == 0);

    ManagedProposal reusable;
    Q512_REQUIRE(fixture.Prepare(2, 100, reusable));
    Q512_REQUIRE(fixture.adapter.GetActiveProposalCount() == 1);
}

void TestUncertainPreservationAndNoReplay()
{
    Fixture fixture("uncertain");
    ManagedProposal proposal;
    Q512_REQUIRE(fixture.Prepare(1, 100, proposal));
    Transaction authorized;
    Q512_REQUIRE(fixture.adapter.Authorize(
        fixture.authorize_token,
        proposal.proposal.id,
        "password",
        authorized,
        RegtestParams()));

    int submissions = 0;
    const auto submitter = [&](const Transaction&) {
        ++submissions;
        return NodeSubmissionResult::Uncertain;
    };
    Q512_REQUIRE(!fixture.adapter.Submit(
        fixture.submit_token, proposal.proposal.id, submitter));
    Q512_REQUIRE(submissions == 1);
    Q512_REQUIRE(
        fixture.Status(proposal.proposal.id) ==
        ProposalStatus::SubmissionUncertain);
    Q512_REQUIRE(fixture.adapter.GetActiveProposalCount() == 0);
    Q512_REQUIRE(fixture.adapter.GetUncertainProposalCount() == 1);
    Q512_REQUIRE(fixture.service.GetPendingProposalCount() == 1);
    Q512_REQUIRE(fixture.service.GetUncertainProposalCount() == 1);
    Q512_REQUIRE(fixture.service.HasPendingRecoveryArtifact(
        proposal.proposal.id));

    ManagedProposal duplicate;
    Q512_REQUIRE(!fixture.Prepare(1, 100, duplicate));
    Q512_REQUIRE(
        fixture.Status(proposal.proposal.id) ==
        ProposalStatus::SubmissionUncertain);
    Q512_REQUIRE(fixture.service.HasPendingRecoveryArtifact(
        proposal.proposal.id));

    Q512_REQUIRE(
        fixture.service.SubmitDetailed(
            proposal.proposal.id,
            submitter) == AgentSubmissionResult::SubmissionUncertain);
    Q512_REQUIRE(submissions == 1);

    Q512_REQUIRE(!fixture.adapter.Submit(
        fixture.submit_token, proposal.proposal.id, submitter));
    Q512_REQUIRE(submissions == 1);
    Q512_REQUIRE(fixture.service.HasPendingRecoveryArtifact(
        proposal.proposal.id));

    ManagedProposal reusable;
    Q512_REQUIRE(fixture.Prepare(2, 100, reusable));
    Q512_REQUIRE(fixture.adapter.GetActiveProposalCount() == 1);
    Q512_REQUIRE(fixture.service.GetPendingProposalCount() == 2);
}

void TestUncertainRecoveryCapacity()
{
    Fixture fixture("uncertain-capacity");
    std::vector<Hash256> uncertain_ids;
    uncertain_ids.reserve(AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS);
    int submissions = 0;

    for (std::uint64_t i = 0;
         i < AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS;
         ++i) {
        ManagedProposal proposal;
        Q512_REQUIRE(fixture.Prepare(30000 + i, 1000, proposal));
        Transaction authorized;
        Q512_REQUIRE(fixture.adapter.Authorize(
            fixture.authorize_token,
            proposal.proposal.id,
            "password",
            authorized,
            RegtestParams()));
        Q512_REQUIRE(!fixture.adapter.Submit(
            fixture.submit_token,
            proposal.proposal.id,
            [&](const Transaction&) {
                ++submissions;
                return NodeSubmissionResult::Uncertain;
            }));
        uncertain_ids.push_back(proposal.proposal.id);
    }

    Q512_REQUIRE(submissions ==
        static_cast<int>(AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS));
    Q512_REQUIRE(fixture.adapter.GetUncertainProposalCount() ==
        AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS);
    Q512_REQUIRE(fixture.service.GetUncertainProposalCount() ==
        AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS);
    Q512_REQUIRE(fixture.service.GetRecoverySlotCount() ==
        AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS);

    ManagedProposal blocked;
    Q512_REQUIRE(fixture.Prepare(40000, 1000, blocked));
    Transaction authorized;
    Q512_REQUIRE(fixture.adapter.Authorize(
        fixture.authorize_token,
        blocked.proposal.id,
        "password",
        authorized,
        RegtestParams()));
    Q512_REQUIRE(!fixture.adapter.Submit(
        fixture.submit_token,
        blocked.proposal.id,
        [&](const Transaction&) {
            ++submissions;
            return NodeSubmissionResult::Uncertain;
        }));
    Q512_REQUIRE(submissions ==
        static_cast<int>(AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS));
    Q512_REQUIRE(
        fixture.Status(blocked.proposal.id) == ProposalStatus::Authorized);
    Q512_REQUIRE(fixture.service.GetRecoverySlotCount() ==
        AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS);

    Q512_REQUIRE(
        fixture.service.SubmitDetailed(
            blocked.proposal.id,
            [&](const Transaction&) {
                ++submissions;
                return NodeSubmissionResult::Uncertain;
            }) == AgentSubmissionResult::Rejected);
    Q512_REQUIRE(submissions ==
        static_cast<int>(AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS));
    Q512_REQUIRE(fixture.service.GetRecoverySlotCount() ==
        AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS);
    for (const auto& id : uncertain_ids) {
        Q512_REQUIRE(fixture.service.HasPendingRecoveryArtifact(id));
    }

    Q512_REQUIRE(fixture.adapter.Cancel(
        fixture.prepare_token, blocked.proposal.id));
    for (std::uint64_t i = 0;
         i < AGENT_SAFE_MAX_TERMINAL_TOMBSTONES + 50;
         ++i) {
        ManagedProposal proposal;
        Q512_REQUIRE(fixture.Prepare(50000 + i, 1000, proposal));
        Q512_REQUIRE(fixture.adapter.Cancel(
            fixture.prepare_token, proposal.proposal.id));
    }
    Q512_REQUIRE(fixture.adapter.GetRetainedTerminalCount() ==
        AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS +
        AGENT_SAFE_MAX_TERMINAL_TOMBSTONES);
    Q512_REQUIRE(fixture.adapter.GetUncertainProposalCount() ==
        AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS);
    Q512_REQUIRE(fixture.service.GetRecoverySlotCount() ==
        AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS);
    for (const auto& id : uncertain_ids) {
        Q512_REQUIRE(fixture.service.HasPendingRecoveryArtifact(id));
    }
}

} // namespace

int main()
{
    TestActiveCapacityAndExpiry();
    TestCancelAndTerminalChurn();
    TestSameIdAndSubmissionCleanup();
    TestUncertainPreservationAndNoReplay();
    TestUncertainRecoveryCapacity();
    return 0;
}
