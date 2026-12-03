#include "test_require.hpp"
#include "wallet/wallet.hpp"
#include "crypto/hash.hpp"
#include "core/transaction_crypto.hpp"
#include <algorithm>
#include <filesystem>
#include <unistd.h>
using namespace q512;
bool Contains(const Bytes& a,const Bytes& b){return std::search(a.begin(),a.end(),b.begin(),b.end())!=a.end();}
int main()
{
 const std::string root="/tmp/q512-artifact-"+std::to_string((long long)getpid());std::filesystem::create_directories(root);Wallet w;Q512_REQUIRE(w.Create(root+"/w.q5w","pw"));KeyPair keys;Q512_REQUIRE(w.GetKeyPair(keys));const auto h=OwnerCommitment(w.PublicKey());Bytes owner(h.begin(),h.end()),recipient(32,0x61);WalletOutput u;u.outpoint.txid.fill(4);u.output={1000,owner};u.confirmed=u.spendable=true;Transaction tx;Q512_REQUIRE(w.CreateSpend({u},recipient,500,10,tx,RegtestParams()));Hash256 proposal{};proposal[0]=1;PendingHistoryArtifact artifact;Q512_REQUIRE(w.PreparePendingHistoryArtifact(proposal,tx,"pw",artifact,RegtestParams()));Q512_REQUIRE(!Contains(artifact.encrypted_wallet_file,keys.secret_key));w.Lock();Q512_REQUIRE(w.CommitPendingHistoryArtifact(artifact,proposal,tx));Q512_REQUIRE(artifact.consumed&&artifact.encrypted_wallet_file.empty()&&w.History().size()==1);Q512_REQUIRE(!w.CommitPendingHistoryArtifact(artifact,proposal,tx));w.Close();Q512_REQUIRE(w.Open(root+"/w.q5w")&&w.Unlock("pw")&&w.History().size()==1);
 Transaction tx2;Q512_REQUIRE(w.CreateSpend({u},recipient,400,10,tx2,RegtestParams()));Hash256 second{};second[0]=2;PendingHistoryArtifact stale;Q512_REQUIRE(w.PreparePendingHistoryArtifact(second,tx2,"pw",stale,RegtestParams()));Q512_REQUIRE(!w.CommitPendingHistoryArtifact(stale,proposal,tx2));Q512_REQUIRE(w.ChangePassword("pw","newpw"));Q512_REQUIRE(!w.CommitPendingHistoryArtifact(stale,second,tx2));w.Close();Q512_REQUIRE(w.Open(root+"/w.q5w")&&w.Unlock("newpw")&&w.History().size()==1);std::error_code ec;std::filesystem::remove_all(root,ec);
}
