#pragma once
#include "wallet/cargo_read.hpp"
#include "wallet/wallet.hpp"
#include "consensus/consensus.hpp"
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>
namespace q512 {
inline constexpr std::size_t AGENT_SAFE_MAX_ACTIVE_PROPOSALS = 128;
inline constexpr std::size_t AGENT_SAFE_MAX_TERMINAL_TOMBSTONES = 256;
inline constexpr std::size_t AGENT_SAFE_MAX_UNCERTAIN_PROPOSALS = 128;
struct SpendingPolicy { Amount maximum_amount{MAX_MONEY}; std::uint64_t maximum_fee{static_cast<std::uint64_t>(MAX_MONEY)}; std::set<Bytes> allowed_recipients{}; };
struct TransactionProposal { Hash256 id{}; Bytes recipient{}; Amount amount{0}; std::uint64_t fee{0}; Amount change{0}; Amount total_input{0}; Amount total_output{0}; std::vector<OutPoint> selected_inputs{}; std::vector<TxOutput> outputs{}; Bytes canonical_unsigned{}; bool fee_rate_mode{false}; WalletFeePriority fee_priority{WalletFeePriority::Standard}; std::uint64_t fee_rate{0}; std::uint64_t serialized_size{0}; };
struct AgentSafeWalletInfo { std::string address{}; Bytes ownership_commitment{}; WalletBalance balance{}; std::vector<WalletTransactionRecord> history{}; };
enum class NodeSubmissionResult : std::uint8_t { Accepted, Rejected, Uncertain };
enum class AgentSubmissionResult : std::uint8_t { Rejected, Submitted, SubmissionUncertain, HistoryCommitFailed };
class AgentSafeWalletService {
public:
    /* One service instance is externally synchronized by its owning client. */
    using Submitter = std::function<NodeSubmissionResult(const Transaction&)>;
    explicit AgentSafeWalletService(Wallet& wallet, SpendingPolicy policy = {});
    ~AgentSafeWalletService();
    AgentSafeWalletService(const AgentSafeWalletService&) = delete;
    AgentSafeWalletService& operator=(const AgentSafeWalletService&) = delete;
    AgentSafeWalletInfo ReadInfo(Network network, const std::vector<WalletOutput>& outputs) const;
    /* v1.0.4: let cargo.read unlock the wallet for the duration of one read.
       The password is held in memory only (never logged, never sent over the
       socket) and cleansed here on replacement and in the destructor. The caller
       cleanses its own copy. An empty
       password turns the feature off, which is the v1.0.3 behaviour:
       cargo.read then answers wallet_locked. */
    void SetCargoPassword(const std::string& password);
    bool HasCargoPassword() const noexcept { return !cargo_password_.empty(); }
    /* v1.0.3 cargo.read (read-only). With a cargo password set, a locked wallet
       is unlocked only after the payload is known to carry cargo, used for the
       one decryption, and locked again on every exit path. */
    CargoReadStatus ReadCargo(const Transaction& transaction, CargoReadResult& result) const;
    bool Prepare(const std::vector<WalletOutput>& available, const Bytes& recipient, Amount amount, std::uint64_t fee, TransactionProposal& proposal);
    bool Prepare(const std::vector<WalletOutput>& available, const Bytes& recipient, Amount amount, WalletFeePolicy fee_policy, TransactionProposal& proposal);
    bool Authorize(const Hash256& proposal_id, const std::string& password, Transaction& authorized, const ChainParams& params = MainnetParams());
    AgentSubmissionResult SubmitDetailed(const Hash256& proposal_id, const Submitter& submitter);
    bool Submit(const Hash256& proposal_id, const Submitter& submitter);
    bool ReserveSubmissionRecovery(const Hash256& proposal_id);
    bool InvalidateProposal(const Hash256& proposal_id);
    std::size_t GetPendingProposalCount() const noexcept;
    std::size_t GetUncertainProposalCount() const noexcept;
    std::size_t GetRecoverySlotCount() const noexcept;
    bool HasPendingRecoveryArtifact(const Hash256& proposal_id) const;
    const SpendingPolicy& Policy() const noexcept { return policy_; }
    bool UpdatePolicy(const SpendingPolicy& policy);
private:
    friend class AgentSafeWalletAdapter;
    struct PendingProposal { TransactionProposal view; std::vector<WalletOutput> available; Transaction unsigned_tx; std::optional<Transaction> authorized; std::optional<PendingHistoryArtifact> artifact; bool uncertain{false}; bool recovery_reserved{false}; };
    void RemoveProposal(std::vector<PendingProposal>::iterator proposal);
    Wallet& wallet_; SpendingPolicy policy_; std::vector<PendingProposal> proposals_; std::string cargo_password_;
};
}
