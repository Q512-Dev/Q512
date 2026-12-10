#include "test_require.hpp"
#include <filesystem>
#include <fstream>
#include <limits>

#include "wallet/wallet.hpp"
#include "crypto/hash.hpp"
#include "core/serialize.hpp"
#include "core/transaction_crypto.hpp"
#include <openssl/evp.h>

namespace {

bool DifferentFiles(
    const std::filesystem::path& a,
    const std::filesystem::path& b)
{
    std::ifstream fa(a, std::ios::binary);
    std::ifstream fb(b, std::ios::binary);

    if (!fa || !fb) {
        return true;
    }

    std::istreambuf_iterator<char> ia(fa);
    std::istreambuf_iterator<char> ib(fb);
    const std::istreambuf_iterator<char> end;

    while (ia != end && ib != end) {
        if (*ia != *ib) {
            return true;
        }
        ++ia;
        ++ib;
    }

    return ia != end || ib != end;
}

void PutU64(q512::Bytes& out, std::uint64_t v) { for (int i=7;i>=0;--i) out.push_back(static_cast<q512::Byte>((v>>(i*8))&0xff)); }
void PutBytes(q512::Bytes& out, const q512::Bytes& v) { PutU64(out,v.size()); out.insert(out.end(),v.begin(),v.end()); }
bool WriteLegacyV2(const std::filesystem::path& path, const std::string& password, const q512::KeyPair& signing, const q512::EncryptionKeyPair& encryption)
{
    q512::Bytes salt(16,0x21), nonce(12,0x32), aad{'Q','5','W','L','T','0','0','1',2,1,1}; PutBytes(aad,salt);PutBytes(aad,nonce);PutBytes(aad,signing.public_key);PutBytes(aad,encryption.public_key);
    q512::Bytes plain{2};PutBytes(plain,signing.secret_key);PutBytes(plain,encryption.secret_key);q512::Bytes key(32);
    if(EVP_PBE_scrypt(password.data(),password.size(),salt.data(),salt.size(),1ULL<<15,8,1,128ULL*1024*1024,key.data(),key.size())!=1)return false;
    EVP_CIPHER_CTX* ctx=EVP_CIPHER_CTX_new();if(!ctx)return false;q512::Bytes cipher(plain.size()+EVP_MAX_BLOCK_LENGTH),tag(16);int written=0,final_written=0;
    bool ok=EVP_EncryptInit_ex(ctx,EVP_aes_256_gcm(),nullptr,nullptr,nullptr)>0&&EVP_CIPHER_CTX_ctrl(ctx,EVP_CTRL_GCM_SET_IVLEN,nonce.size(),nullptr)>0&&EVP_EncryptInit_ex(ctx,nullptr,nullptr,key.data(),nonce.data())>0&&EVP_EncryptUpdate(ctx,nullptr,&written,aad.data(),aad.size())>0;
    written=0;if(ok)ok=EVP_EncryptUpdate(ctx,cipher.data(),&written,plain.data(),plain.size())>0;if(ok)ok=EVP_EncryptFinal_ex(ctx,cipher.data()+written,&final_written)>0;if(ok)ok=EVP_CIPHER_CTX_ctrl(ctx,EVP_CTRL_GCM_GET_TAG,tag.size(),tag.data())>0;EVP_CIPHER_CTX_free(ctx);if(!ok)return false;cipher.resize(written+final_written);
    q512::Bytes file=aad;PutU64(file,cipher.size());file.insert(file.end(),cipher.begin(),cipher.end());PutBytes(file,tag);std::ofstream output(path,std::ios::binary|std::ios::trunc);output.write(reinterpret_cast<const char*>(file.data()),file.size());return static_cast<bool>(output);
}

} // namespace

int main()
{
    const auto root =
        std::filesystem::temp_directory_path() /
        "q512-wallet-tests";

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);
    Q512_REQUIRE(!ec);

    const auto wallet_path = root / "wallet.q5w";
    const auto backup_path = root / "wallet-backup.q5w";
    const auto export_path = root / "wallet-export.q5w";
    const auto restored_path = root / "wallet-restored.q5w";
    const auto legacy_path = root / "wallet-legacy.q5w";
    const auto legacy_v2_path = root / "wallet-v2.q5w";

    const std::string password = "correct horse battery staple";
    const std::string new_password = "new password for q512";

    q512::Wallet wallet;

    Q512_REQUIRE(wallet.Create(
        wallet_path.string(),
        password));

    Q512_REQUIRE(wallet.IsOpen());
    Q512_REQUIRE(!wallet.IsLocked());
    Q512_REQUIRE(!wallet.PublicKey().empty());
    Q512_REQUIRE(!wallet.EncryptionPublicKey().empty());
    Q512_REQUIRE(!wallet.Address(q512::Network::Mainnet).empty());
    Q512_REQUIRE(wallet.Capabilities().signature_algorithm ==
        q512::SignatureAlgorithm::ML_DSA_87);
    Q512_REQUIRE(wallet.Capabilities().kem_algorithm ==
        q512::KemAlgorithm::ML_KEM_1024);

    q512::KeyPair signing;
    q512::EncryptionKeyPair encryption;

    Q512_REQUIRE(wallet.GetKeyPair(signing));
    Q512_REQUIRE(wallet.GetEncryptionKeyPair(encryption));
    Q512_REQUIRE(!signing.secret_key.empty());
    Q512_REQUIRE(!encryption.secret_key.empty());

    wallet.Lock();

    Q512_REQUIRE(wallet.IsLocked());
    Q512_REQUIRE(!wallet.GetKeyPair(signing));
    Q512_REQUIRE(!wallet.GetEncryptionKeyPair(encryption));

    Q512_REQUIRE(!wallet.Unlock("wrong password"));
    Q512_REQUIRE(wallet.IsLocked());

    Q512_REQUIRE(wallet.Unlock(password));
    Q512_REQUIRE(!wallet.IsLocked());

    const auto original_public_key = wallet.PublicKey();
    const auto original_encryption_public_key =
        wallet.EncryptionPublicKey();

    Q512_REQUIRE(wallet.Backup(backup_path.string()));
    Q512_REQUIRE(wallet.ExportEncrypted(export_path.string()));
    Q512_REQUIRE(std::filesystem::exists(backup_path));
    Q512_REQUIRE(std::filesystem::exists(export_path));
    Q512_REQUIRE(!DifferentFiles(backup_path, export_path));

    std::filesystem::copy_file(
        backup_path,
        legacy_path,
        std::filesystem::copy_options::overwrite_existing,
        ec);
    Q512_REQUIRE(!ec);
    {
        std::fstream legacy(
            legacy_path,
            std::ios::binary | std::ios::in | std::ios::out);
        Q512_REQUIRE(static_cast<bool>(legacy));
        legacy.seekp(8);
        const char old_version = 1;
        legacy.write(&old_version, 1);
        Q512_REQUIRE(static_cast<bool>(legacy));
    }
    q512::Wallet unsupported_legacy;
    Q512_REQUIRE(!unsupported_legacy.Open(legacy_path.string()));

    Q512_REQUIRE(wallet.ChangePassword(
        password,
        new_password));

    wallet.Lock();
    Q512_REQUIRE(!wallet.Unlock(password));
    Q512_REQUIRE(wallet.IsLocked());
    Q512_REQUIRE(wallet.Unlock(new_password));

    Q512_REQUIRE(wallet.PublicKey() == original_public_key);
    Q512_REQUIRE(wallet.EncryptionPublicKey() ==
           original_encryption_public_key);

    Q512_REQUIRE(wallet.ExportEncrypted(
        restored_path.string()));

    q512::Wallet restored;
    Q512_REQUIRE(restored.Open(restored_path.string()));
    Q512_REQUIRE(restored.IsLocked());
    Q512_REQUIRE(restored.PublicKey() == original_public_key);
    Q512_REQUIRE(restored.Unlock(new_password));
    Q512_REQUIRE(!restored.IsLocked());

    q512::KeyPair restored_signing;
    Q512_REQUIRE(restored.GetKeyPair(restored_signing));
    Q512_REQUIRE(restored_signing.public_key ==
           original_public_key);

    const q512::Hash256 owner_hash = q512::OwnerCommitment(wallet.PublicKey());
    q512::WalletOutput available;
    available.outpoint.txid.fill(0x42);
    available.output.value = 1000;
    available.output.script.assign(owner_hash.begin(), owner_hash.end());
    available.confirmed = true;
    available.spendable = true;
    q512::Transaction pending;
    q512::Bytes recipient(32, 0x33);
    Q512_REQUIRE(wallet.CreateSpend({available}, recipient, 500, 10, pending));
    Q512_REQUIRE(pending.fee == 10);

    std::vector<q512::WalletOutput> fee_outputs;
    for (q512::Byte marker = 1; marker <= 3; ++marker) {
        q512::WalletOutput output;
        output.outpoint.txid.fill(marker);
        output.output.value = 100000;
        output.output.script.assign(owner_hash.begin(), owner_hash.end());
        output.confirmed = true;
        output.spendable = true;
        fee_outputs.push_back(std::move(output));
    }

    q512::Transaction slow_spend;
    q512::Transaction standard_spend;
    q512::Transaction fast_spend;
    q512::WalletFeeResult slow_fee;
    q512::WalletFeeResult standard_fee;
    q512::WalletFeeResult fast_fee;
    Q512_REQUIRE(wallet.CreateSpendWithFeeRate(
        fee_outputs, recipient, 90000, q512::WalletFeePolicy::Slow(),
        slow_spend, slow_fee));
    Q512_REQUIRE(wallet.CreateSpendWithFeeRate(
        fee_outputs, recipient, 90000, q512::WalletFeePolicy::Standard(),
        standard_spend, standard_fee));
    Q512_REQUIRE(wallet.CreateSpendWithFeeRate(
        fee_outputs, recipient, 90000, q512::WalletFeePolicy::Fast(),
        fast_spend, fast_fee));
    Q512_REQUIRE(slow_fee.base_units_per_byte == 1);
    Q512_REQUIRE(standard_fee.base_units_per_byte == 2);
    Q512_REQUIRE(fast_fee.base_units_per_byte == 4);
    Q512_REQUIRE(q512::WalletFeePolicy{}.priority ==
        q512::WalletFeePriority::Standard);
    Q512_REQUIRE(q512::WalletFeePolicy{}.base_units_per_byte ==
        q512::WALLET_STANDARD_FEE_RATE);
    Q512_REQUIRE(slow_fee.fee < standard_fee.fee);
    Q512_REQUIRE(standard_fee.fee < fast_fee.fee);
    Q512_REQUIRE(slow_fee.fee == slow_fee.base_units_per_byte *
        slow_fee.serialized_size);
    Q512_REQUIRE(standard_fee.fee == standard_fee.base_units_per_byte *
        standard_fee.serialized_size);
    Q512_REQUIRE(fast_fee.fee == fast_fee.base_units_per_byte *
        fast_fee.serialized_size);
    Q512_REQUIRE(slow_fee.serialized_size ==
        q512::SerializeTransaction(slow_spend).size());
    Q512_REQUIRE(slow_fee.serialized_size > 4096);
    Q512_REQUIRE(slow_spend.inputs.size() == 1);
    Q512_REQUIRE(slow_spend.outputs.size() == 2);
    Q512_REQUIRE(fast_spend.inputs.size() == 2);
    Q512_REQUIRE(slow_fee.iterations <=
        q512::WALLET_FEE_CONVERGENCE_LIMIT);
    Q512_REQUIRE(standard_fee.iterations <=
        q512::WALLET_FEE_CONVERGENCE_LIMIT);
    Q512_REQUIRE(fast_fee.iterations <=
        q512::WALLET_FEE_CONVERGENCE_LIMIT);

    wallet.Lock();
    q512::Transaction prepared_standard;
    q512::WalletFeeResult prepared_standard_fee;
    Q512_REQUIRE(wallet.PrepareSpendWithFeeRate(
        fee_outputs, recipient, 90000,
        q512::WalletFeePolicy::Standard(),
        prepared_standard, prepared_standard_fee));
    Q512_REQUIRE(wallet.IsLocked());
    Q512_REQUIRE(wallet.Unlock(new_password));
    q512::Transaction unsigned_standard = standard_spend;
    unsigned_standard.signature.clear();
    Q512_REQUIRE(q512::SerializeTransaction(prepared_standard) ==
        q512::SerializeTransaction(unsigned_standard));
    Q512_REQUIRE(prepared_standard_fee.fee == standard_fee.fee);
    Q512_REQUIRE(prepared_standard_fee.serialized_size ==
        standard_fee.serialized_size);

    q512::WalletOutput exact_output = fee_outputs.front();
    exact_output.output.value = 90000 + static_cast<q512::Amount>(slow_fee.fee);
    q512::Transaction no_change_spend;
    q512::WalletFeeResult no_change_fee;
    Q512_REQUIRE(wallet.CreateSpendWithFeeRate(
        {exact_output}, recipient, 90000, q512::WalletFeePolicy::Slow(),
        no_change_spend, no_change_fee));
    Q512_REQUIRE(no_change_spend.outputs.size() == 1);
    Q512_REQUIRE(no_change_fee.fee >= no_change_fee.base_units_per_byte *
        no_change_fee.serialized_size);
    Q512_REQUIRE(no_change_fee.iterations <=
        q512::WALLET_FEE_CONVERGENCE_LIMIT);

    q512::WalletOutput insufficient = fee_outputs.front();
    insufficient.output.value = 90000;
    q512::Transaction rejected_fee_spend;
    q512::WalletFeeResult rejected_fee;
    Q512_REQUIRE(!wallet.CreateSpendWithFeeRate(
        {insufficient}, recipient, 90000, q512::WalletFeePolicy::Slow(),
        rejected_fee_spend, rejected_fee));
    Q512_REQUIRE(!wallet.CreateSpendWithFeeRate(
        fee_outputs, recipient, 90000,
        q512::WalletFeePolicy::Custom(
            std::numeric_limits<std::uint64_t>::max()),
        rejected_fee_spend, rejected_fee));
    Q512_REQUIRE(!wallet.CreateSpendWithFeeRate(
        fee_outputs, recipient, 90000, q512::WalletFeePolicy::Custom(0),
        rejected_fee_spend, rejected_fee));

    Q512_REQUIRE(wallet.RecordPendingOutgoing(pending, new_password));
    Q512_REQUIRE(wallet.RecordPendingOutgoing(pending, new_password));
    Q512_REQUIRE(wallet.History().size() == 1);
    const auto pending_id = q512::TransactionId(pending);
    Q512_REQUIRE(wallet.History().front().txid == pending_id);
    wallet.Close();
    Q512_REQUIRE(wallet.Open(wallet_path.string()));
    Q512_REQUIRE(wallet.Unlock(new_password));
    Q512_REQUIRE(wallet.History().size() == 1);
    Q512_REQUIRE(wallet.History().front().state == q512::WalletTransactionState::Pending);

    const auto corrupt_path = root / "wallet-corrupt.q5w";
    std::filesystem::copy_file(wallet_path, corrupt_path, std::filesystem::copy_options::overwrite_existing, ec);
    Q512_REQUIRE(!ec);
    { std::fstream corrupt(corrupt_path, std::ios::binary | std::ios::in | std::ios::out); corrupt.seekp(-1, std::ios::end); char byte = 0; corrupt.write(&byte, 1); }
    q512::Wallet corrupt;
    Q512_REQUIRE(corrupt.Open(corrupt_path.string()));
    Q512_REQUIRE(!corrupt.Unlock(new_password));
    q512::Wallet still_valid;
    Q512_REQUIRE(still_valid.Open(wallet_path.string()));
    Q512_REQUIRE(still_valid.Unlock(new_password));
    Q512_REQUIRE(still_valid.History().size() == 1);

    q512::WalletTransactionRecord history_record;
    history_record.txid = pending_id;
    history_record.direction = q512::WalletTransactionDirection::Self;
    history_record.state = q512::WalletTransactionState::Confirmed;
    history_record.amount = 500;
    history_record.fee = 10;
    history_record.block_hash.fill(0x71);
    history_record.block_height = 42;
    Q512_REQUIRE(wallet.ReplaceHistory({history_record}, new_password));
    wallet.Close(); Q512_REQUIRE(wallet.Open(wallet_path.string())); Q512_REQUIRE(wallet.Unlock(new_password));
    Q512_REQUIRE(wallet.History().size() == 1 && wallet.History()[0].direction == q512::WalletTransactionDirection::Self);
    auto orphaned = wallet.History(); orphaned[0].state = q512::WalletTransactionState::Orphaned;
    Q512_REQUIRE(wallet.ReplaceHistory(orphaned, new_password));
    auto reconfirmed = wallet.History(); reconfirmed[0].state = q512::WalletTransactionState::Confirmed; reconfirmed[0].block_hash.fill(0x72); reconfirmed[0].block_height = 44;
    Q512_REQUIRE(wallet.ReplaceHistory(reconfirmed, new_password));
    Q512_REQUIRE(wallet.History().size() == 1 && wallet.History()[0].state == q512::WalletTransactionState::Confirmed && wallet.History()[0].block_height == 44);

    const auto preserved_key = wallet.PublicKey();
    const auto preserved_history = wallet.History();
#ifndef _WIN32
    /* Windows (and wine) do not stop writes into a read-only directory, so
       this assertion only holds on Unix. */
    std::filesystem::permissions(root, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec, std::filesystem::perm_options::replace, ec);
    Q512_REQUIRE(!ec);
    auto unwritable_update = preserved_history; unwritable_update[0].block_height = 99;
    Q512_REQUIRE(!wallet.ReplaceHistory(unwritable_update, new_password));
    std::filesystem::permissions(root, std::filesystem::perms::owner_all, std::filesystem::perm_options::replace, ec);
    Q512_REQUIRE(!ec);
#endif
    Q512_REQUIRE(wallet.History()[0].block_height == 44);
    q512::Wallet after_failed_write;
    Q512_REQUIRE(after_failed_write.Open(wallet_path.string()));
    Q512_REQUIRE(after_failed_write.Unlock(new_password));
    Q512_REQUIRE(after_failed_write.PublicKey() == preserved_key);
    Q512_REQUIRE(after_failed_write.History().size() == 1 && after_failed_write.History()[0].block_height == 44);

    Q512_REQUIRE(WriteLegacyV2(legacy_v2_path, password, signing, encryption));
    q512::Wallet legacy_v2;
    Q512_REQUIRE(legacy_v2.Open(legacy_v2_path.string()));
    Q512_REQUIRE(legacy_v2.Unlock(password));
    Q512_REQUIRE(legacy_v2.PublicKey() == original_public_key);
    Q512_REQUIRE(legacy_v2.EncryptionPublicKey() == original_encryption_public_key);
    Q512_REQUIRE(legacy_v2.History().empty());
    Q512_REQUIRE(legacy_v2.ReplaceHistory({history_record}, password));
    legacy_v2.Close();
    Q512_REQUIRE(legacy_v2.Open(legacy_v2_path.string()));
    Q512_REQUIRE(legacy_v2.Unlock(password));
    Q512_REQUIRE(legacy_v2.PublicKey() == original_public_key);
    Q512_REQUIRE(legacy_v2.EncryptionPublicKey() == original_encryption_public_key);
    Q512_REQUIRE(legacy_v2.History().size() == 1 && legacy_v2.History()[0].txid == history_record.txid);

    q512::Wallet rejected_import;
    Q512_REQUIRE(rejected_import.Create(
        (root / "rejected-import-target.q5w").string(),
        "temporary rejected-import password"));

    const auto rejected_import_public_key =
        rejected_import.PublicKey();

    Q512_REQUIRE(!rejected_import.ImportEncrypted(
        backup_path.string(),
        "incorrect import password"));

    Q512_REQUIRE(rejected_import.IsOpen());
    Q512_REQUIRE(!rejected_import.IsLocked());
    Q512_REQUIRE(rejected_import.PublicKey() ==
        rejected_import_public_key);

    q512::Wallet imported;
    Q512_REQUIRE(imported.Create(
        (root / "import-target.q5w").string(),
        "temporary password"));

    Q512_REQUIRE(imported.ImportEncrypted(
        backup_path.string(),
        password));

    Q512_REQUIRE(imported.PublicKey() == original_public_key);
    Q512_REQUIRE(imported.IsOpen());
    Q512_REQUIRE(!imported.IsLocked());

    imported.Lock();
    Q512_REQUIRE(imported.Unlock(password));

    // A backup remains independently restorable.
    q512::Wallet restored_backup;
    Q512_REQUIRE(restored_backup.Create(
        (root / "backup-target.q5w").string(),
        "temporary password 2"));
    Q512_REQUIRE(restored_backup.Restore(
        backup_path.string(),
        password));
    Q512_REQUIRE(restored_backup.PublicKey() ==
           original_public_key);
    Q512_REQUIRE(restored_backup.Unlock(password));

    // Cleanup is deliberately explicit so a failed assertion leaves
    // the files available for inspection during local debugging.
    std::filesystem::remove_all(root, ec);
    return 0;
}
