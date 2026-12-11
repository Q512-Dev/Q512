cmake_minimum_required(VERSION 3.20)

project(Q512 VERSION 1.0.3 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Version + short git commit, baked into --version, RPC and the wallet window.
set(Q512_GIT_COMMIT "unknown")
find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(
        COMMAND ${GIT_EXECUTABLE} -C "${CMAKE_SOURCE_DIR}" rev-parse --short=7 HEAD
        OUTPUT_VARIABLE Q512_GIT_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
endif()
if(NOT Q512_GIT_COMMIT)
    set(Q512_GIT_COMMIT "unknown")
endif()
configure_file(
    "${CMAKE_SOURCE_DIR}/src/compat/build_info.hpp.in"
    "${CMAKE_BINARY_DIR}/generated/compat/build_info.hpp"
    @ONLY)

find_package(OpenSSL REQUIRED)
find_package(Boost CONFIG REQUIRED)

find_library(OQS_LIBRARY
    NAMES oqs
    PATHS /usr/local/lib /usr/lib
    REQUIRED
)

add_subdirectory(
    third_party/RandomX
    EXCLUDE_FROM_ALL
)

option(Q512_BUILD_TESTS "Build Q512 tests" ON)
option(Q512_BUILD_GUI "Build the Qt6 desktop wallet/node GUI" OFF)
option(
    Q512_ENABLE_PROVISIONAL_MAINNET
    "Build an explicit development-only provisional-mainnet bypass"
    OFF
)

# The unit and integration suite mines blocks on the trivial development
# chain, so it builds only in devtest configurations. A production
# configuration with tests enabled still gets the production smoke tests.
set(Q512_BUILD_TEST_SUITE OFF)
if(Q512_BUILD_TESTS AND Q512_ENABLE_PROVISIONAL_MAINNET)
    set(Q512_BUILD_TEST_SUITE ON)
elseif(Q512_BUILD_TESTS)
    message(STATUS "Q512: production mainnet configuration; building only the "
        "production smoke tests. Configure with "
        "-DQ512_ENABLE_PROVISIONAL_MAINNET=ON for the full test suite.")
endif()

add_library(q512_core STATIC
    src/core/types.cpp
    src/core/serialize.cpp
    src/core/address.cpp
    src/crypto/hash.cpp
    src/crypto/pq.cpp
    src/crypto/encryption.cpp
    src/core/transaction_crypto.cpp
    src/consensus/transaction_validation.cpp
    src/consensus/utxo.cpp
    src/consensus/pow.cpp
    src/consensus/consensus.cpp
    src/consensus/activation.cpp
    src/consensus/chain_params.cpp
    src/consensus/genesis.cpp
    src/consensus/merge_mining.cpp
    src/chain/block.cpp
    src/chain/chain.cpp
    src/chain/checkpoints.cpp
    src/node/db.cpp
    src/node/block_processor.cpp
    src/node/block_template.cpp
    src/node/mempool.cpp
    src/node/endpoint.cpp
    src/node/sync.cpp
    src/node/header_cache.cpp
    src/node/address_policy.cpp
    src/node/p2p.cpp
    src/node/upnp.cpp
    src/node/rpc.cpp
    src/wallet/wallet.cpp
    src/wallet/cargo.cpp
)

# Agent-Safe (the AI port): AF_UNIX socket + uid checks on Unix, a local
# named pipe + SID checks and owner-only DACLs on Windows (v1.0.3).
option(Q512_ENABLE_AGENT_SAFE
    "Build the Agent-Safe wallet IPC (AI port)"
    ON)
if(Q512_ENABLE_AGENT_SAFE)
    target_sources(q512_core PRIVATE
        src/wallet/agent_safe_fs.cpp
        src/wallet/agent_safe_service.cpp
        src/wallet/agent_safe_adapter.cpp
        src/wallet/cargo_read.cpp
        src/wallet/agent_safe_state.cpp
        src/wallet/agent_token_store.cpp
        src/wallet/agent_safe_ipc.cpp
        src/wallet/agent_safe_ipc_client.cpp)
endif()

target_include_directories(q512_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_include_directories(q512_core PUBLIC ${CMAKE_BINARY_DIR}/generated)
target_include_directories(q512_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/RandomX/src)

find_library(LMDB_LIBRARY NAMES lmdb REQUIRED)
find_path(LMDB_INCLUDE_DIR NAMES lmdb.h REQUIRED)
target_include_directories(q512_core PUBLIC ${LMDB_INCLUDE_DIR})
target_link_libraries(q512_core PUBLIC OpenSSL::Crypto Boost::headers ${OQS_LIBRARY} randomx ${LMDB_LIBRARY})

if(WIN32)
    # Windows 10+ APIs (WSAPoll, inet_pton) and Winsock.
    find_path(OQS_INCLUDE_DIR NAMES oqs/oqs.h REQUIRED)
    target_include_directories(q512_core PUBLIC ${OQS_INCLUDE_DIR})
    target_compile_definitions(q512_core PUBLIC _WIN32_WINNT=0x0A00 WINVER=0x0A00)
    target_link_libraries(q512_core PUBLIC ws2_32 advapi32 crypt32 bcrypt)
endif()

# Optional UPnP port mapping (opt-in at runtime, off by default). Uses a
# static miniupnpc when one is found in the dependency prefix; otherwise
# the node builds without it and the UPnP setting is a logged no-op.
option(Q512_ENABLE_UPNP "Link miniupnpc for the opt-in UPnP port mapping" ON)
set(Q512_HAVE_MINIUPNPC 0)
if(Q512_ENABLE_UPNP)
    find_path(MINIUPNPC_INCLUDE_DIR NAMES miniupnpc/miniupnpc.h)
    find_library(MINIUPNPC_LIBRARY NAMES libminiupnpc.a miniupnpc)
    if(MINIUPNPC_INCLUDE_DIR AND MINIUPNPC_LIBRARY)
        set(Q512_HAVE_MINIUPNPC 1)
        target_include_directories(q512_core PRIVATE ${MINIUPNPC_INCLUDE_DIR})
        target_link_libraries(q512_core PUBLIC ${MINIUPNPC_LIBRARY})
        target_compile_definitions(q512_core PRIVATE MINIUPNP_STATICLIB)
        if(WIN32)
            target_link_libraries(q512_core PUBLIC iphlpapi ws2_32)
        endif()
        message(STATUS "UPnP: using miniupnpc ${MINIUPNPC_LIBRARY}")
    else()
        message(STATUS "UPnP: miniupnpc not found; building without UPnP")
    endif()
endif()
target_compile_definitions(q512_core PRIVATE Q512_HAVE_MINIUPNPC=${Q512_HAVE_MINIUPNPC})

if(Q512_ENABLE_PROVISIONAL_MAINNET)
    target_compile_definitions(q512_core PUBLIC
        Q512_ENABLE_PROVISIONAL_MAINNET=1)
else()
    target_compile_definitions(q512_core PUBLIC
        Q512_ENABLE_PROVISIONAL_MAINNET=0)
endif()

if(Q512_BUILD_TEST_SUITE)
    enable_testing()

    add_executable(q512_core_tests tests/unit/core_tests.cpp)
    target_link_libraries(q512_core_tests PRIVATE q512_core)
    add_test(NAME q512_core_tests COMMAND q512_core_tests)

    add_executable(q512_serialization_tests tests/unit/serialization_tests.cpp)
    target_link_libraries(q512_serialization_tests PRIVATE q512_core)
    add_test(NAME q512_serialization_tests COMMAND q512_serialization_tests)

    add_executable(q512_deserializer_robustness_tests
        tests/unit/deserializer_robustness_tests.cpp)
    target_link_libraries(q512_deserializer_robustness_tests PRIVATE q512_core)
    add_test(NAME q512_deserializer_robustness_tests
        COMMAND q512_deserializer_robustness_tests)

    add_executable(q512_encryption_tests tests/unit/encryption_tests.cpp)
    target_link_libraries(q512_encryption_tests PRIVATE q512_core)
    add_test(NAME q512_encryption_tests COMMAND q512_encryption_tests)

    add_executable(q512_encrypted_ai_payload_poc_tests
        tests/unit/encrypted_ai_payload_poc_tests.cpp)
    target_link_libraries(q512_encrypted_ai_payload_poc_tests PRIVATE q512_core)
    add_test(NAME q512_encrypted_ai_payload_poc_tests
        COMMAND q512_encrypted_ai_payload_poc_tests)

    add_executable(q512_transaction_crypto_tests tests/unit/transaction_crypto_tests.cpp)
    target_link_libraries(q512_transaction_crypto_tests PRIVATE q512_core)
    add_test(NAME q512_transaction_crypto_tests COMMAND q512_transaction_crypto_tests)

    add_executable(q512_transaction_validation_tests tests/unit/transaction_validation_tests.cpp)
    target_link_libraries(q512_transaction_validation_tests PRIVATE q512_core)
    add_test(NAME q512_transaction_validation_tests COMMAND q512_transaction_validation_tests)

    add_executable(q512_utxo_tests tests/unit/utxo_tests.cpp)
    target_link_libraries(q512_utxo_tests PRIVATE q512_core)
    add_test(NAME q512_utxo_tests COMMAND q512_utxo_tests)

    add_executable(q512_block_tests tests/unit/block_tests.cpp)
    target_link_libraries(q512_block_tests PRIVATE q512_core)
    add_test(NAME q512_block_tests COMMAND q512_block_tests)

    add_executable(q512_chain_tests tests/unit/chain_tests.cpp)
    target_link_libraries(q512_chain_tests PRIVATE q512_core)
    add_test(NAME q512_chain_tests COMMAND q512_chain_tests)

    add_executable(q512_checkpoint_tests tests/unit/checkpoint_tests.cpp)
    target_link_libraries(q512_checkpoint_tests PRIVATE q512_core)
    add_test(NAME q512_checkpoint_tests COMMAND q512_checkpoint_tests)

    add_executable(q512_header_cache_tests tests/unit/header_cache_tests.cpp)
    target_link_libraries(q512_header_cache_tests PRIVATE q512_core)
    add_test(NAME q512_header_cache_tests COMMAND q512_header_cache_tests)

    add_executable(q512_header_cache_sync_tests tests/unit/header_cache_sync_tests.cpp)
    target_link_libraries(q512_header_cache_sync_tests PRIVATE q512_core)
    add_test(NAME q512_header_cache_sync_tests COMMAND q512_header_cache_sync_tests)

    add_executable(q512_sync_log_progress_tests tests/unit/sync_log_progress_tests.cpp)
    target_link_libraries(q512_sync_log_progress_tests PRIVATE q512_core)
    add_test(NAME q512_sync_log_progress_tests COMMAND q512_sync_log_progress_tests)

    add_executable(q512_subver_tests tests/unit/subver_tests.cpp)
    target_link_libraries(q512_subver_tests PRIVATE q512_core)
    add_test(NAME q512_subver_tests COMMAND q512_subver_tests)

    add_executable(q512_p2p_patience_tests tests/unit/p2p_patience_tests.cpp)
    target_link_libraries(q512_p2p_patience_tests PRIVATE q512_core)
    add_test(NAME q512_p2p_patience_tests COMMAND q512_p2p_patience_tests)

    add_executable(q512_address_policy_tests tests/unit/address_policy_tests.cpp)
    target_link_libraries(q512_address_policy_tests PRIVATE q512_core)
    add_test(NAME q512_address_policy_tests COMMAND q512_address_policy_tests)

    add_executable(q512_address_book_tests tests/unit/address_book_tests.cpp)
    target_link_libraries(q512_address_book_tests PRIVATE q512_core)
    add_test(NAME q512_address_book_tests COMMAND q512_address_book_tests)

    add_executable(q512_outbound_discovery_tests tests/unit/outbound_discovery_tests.cpp)
    target_link_libraries(q512_outbound_discovery_tests PRIVATE q512_core)
    add_test(NAME q512_outbound_discovery_tests COMMAND q512_outbound_discovery_tests)

    add_executable(q512_builder_rpc_tests tests/unit/builder_rpc_tests.cpp)
    target_link_libraries(q512_builder_rpc_tests PRIVATE q512_core)
    add_test(NAME q512_builder_rpc_tests COMMAND q512_builder_rpc_tests)

    add_executable(q512_probe_back_tests tests/unit/probe_back_tests.cpp)
    target_link_libraries(q512_probe_back_tests PRIVATE q512_core)
    add_test(NAME q512_probe_back_tests COMMAND q512_probe_back_tests)

    add_executable(q512_subsidy_tests tests/unit/subsidy_tests.cpp)
    target_link_libraries(q512_subsidy_tests PRIVATE q512_core)
    add_test(NAME q512_subsidy_tests COMMAND q512_subsidy_tests)

    add_executable(q512_pow_tests tests/unit/pow_tests.cpp)
    target_link_libraries(q512_pow_tests PRIVATE q512_core)
    add_test(NAME q512_pow_tests COMMAND q512_pow_tests)

    add_executable(q512_sync_tests tests/unit/sync_tests.cpp)
    target_link_libraries(q512_sync_tests PRIVATE q512_core)
    add_test(NAME q512_sync_tests COMMAND q512_sync_tests)

    add_executable(q512_p2p_structured_robustness_tests
        tests/unit/p2p_structured_robustness_tests.cpp)
    target_link_libraries(q512_p2p_structured_robustness_tests PRIVATE q512_core)
    add_test(NAME q512_p2p_structured_robustness_tests
        COMMAND q512_p2p_structured_robustness_tests)

    add_executable(q512_monetary_safety_tests tests/unit/monetary_safety_tests.cpp)
    target_link_libraries(q512_monetary_safety_tests PRIVATE q512_core)
    add_test(NAME q512_monetary_safety_tests COMMAND q512_monetary_safety_tests)

    add_executable(q512_consensus_hardening_tests tests/unit/consensus_hardening_tests.cpp)
    target_link_libraries(q512_consensus_hardening_tests PRIVATE q512_core)
    add_test(NAME q512_consensus_hardening_tests COMMAND q512_consensus_hardening_tests)

    add_executable(q512_activation_tests tests/unit/activation_tests.cpp)
    target_link_libraries(q512_activation_tests PRIVATE q512_core)
    add_test(NAME q512_activation_tests COMMAND q512_activation_tests)

    add_executable(q512_freeze_readiness_tests tests/unit/freeze_readiness_tests.cpp)
    target_link_libraries(q512_freeze_readiness_tests PRIVATE q512_core)
    add_test(NAME q512_freeze_readiness_tests COMMAND q512_freeze_readiness_tests)

    add_executable(q512_consensus_freeze_blocker_tests tests/unit/consensus_freeze_blocker_tests.cpp)
    target_link_libraries(q512_consensus_freeze_blocker_tests PRIVATE q512_core)
    add_test(NAME q512_consensus_freeze_blocker_tests COMMAND q512_consensus_freeze_blocker_tests)

    add_executable(q512_chainstate_scalability_tests tests/unit/chainstate_scalability_tests.cpp)
    target_link_libraries(q512_chainstate_scalability_tests PRIVATE q512_core)
    add_test(NAME q512_chainstate_scalability_tests COMMAND q512_chainstate_scalability_tests)

    add_executable(q512_capacity_measurement_tests
        tests/unit/capacity_measurement_tests.cpp)
    target_link_libraries(q512_capacity_measurement_tests PRIVATE q512_core)
    add_test(NAME q512_capacity_measurement_tests
        COMMAND q512_capacity_measurement_tests)

    add_executable(q512_chain_exception_safety_tests tests/unit/chain_exception_safety_tests.cpp)
    target_link_libraries(q512_chain_exception_safety_tests PRIVATE q512_core)
    add_test(NAME q512_chain_exception_safety_tests COMMAND q512_chain_exception_safety_tests)

    add_executable(q512_network_identity_tests tests/unit/network_identity_tests.cpp)
    target_link_libraries(q512_network_identity_tests PRIVATE q512_core)
    add_test(NAME q512_network_identity_tests COMMAND q512_network_identity_tests)

    add_executable(q512_endpoint_tests tests/unit/endpoint_tests.cpp)
    target_link_libraries(q512_endpoint_tests PRIVATE q512_core)
    add_test(NAME q512_endpoint_tests COMMAND q512_endpoint_tests)
endif()

add_executable(q512d src/node/main.cpp)
target_link_libraries(q512d PRIVATE q512_core)

# Spawns q512d with fork/exec/prctl, so it is POSIX-only.
if(Q512_BUILD_TEST_SUITE AND NOT WIN32)
    add_executable(q512_live_encrypted_ai_payload_tests
        tests/integration/live_encrypted_ai_payload_tests.cpp
        src/miner/miner.cpp
        src/miner/rpc_client.cpp)
    target_link_libraries(q512_live_encrypted_ai_payload_tests PRIVATE q512_core)
    add_dependencies(q512_live_encrypted_ai_payload_tests q512d)
    add_test(NAME q512_live_encrypted_ai_payload_tests
        COMMAND q512_live_encrypted_ai_payload_tests $<TARGET_FILE:q512d>)
    set_tests_properties(q512_live_encrypted_ai_payload_tests PROPERTIES
        LABELS "integration;crypto")
elseif(Q512_BUILD_TEST_SUITE)
    message(STATUS "q512_live_encrypted_ai_payload_tests: POSIX-only (fork/exec/prctl process harness); not built on Windows")
endif()

# Reproduces the launch genesis nonce search; not installed or packaged.
add_executable(q512-genesis-miner EXCLUDE_FROM_ALL
    contrib/genesis/mine_genesis.cpp)
target_link_libraries(q512-genesis-miner PRIVATE q512_core)

add_executable(q512-miner
    src/miner/main.cpp
    src/miner/miner.cpp
    src/miner/rpc_client.cpp)
target_link_libraries(q512-miner PRIVATE q512_core)

add_executable(q512-p2q512
    src/pool/p2q512_main.cpp
    src/pool/share_target.cpp
    src/pool/sharechain.cpp
    src/pool/sharechain_protocol.cpp
    src/pool/share_peer.cpp
    src/pool/stratum_protocol.cpp
    src/miner/miner.cpp
    src/miner/rpc_client.cpp)
target_link_libraries(q512-p2q512 PRIVATE q512_core)

add_library(q512_reference_miner_core STATIC
    src/core/types.cpp
    src/core/serialize.cpp
    src/consensus/pow.cpp
    src/pool/share_target.cpp)
target_include_directories(q512_reference_miner_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/RandomX/src)
target_link_libraries(q512_reference_miner_core PUBLIC Boost::headers randomx)

add_executable(q512-reference-miner
    src/pool/reference_miner_main.cpp
    src/pool/stratum_protocol.cpp)
target_link_libraries(q512-reference-miner PRIVATE q512_reference_miner_core)
if(WIN32)
    target_link_libraries(q512-reference-miner PRIVATE ws2_32)
endif()

if(Q512_BUILD_TEST_SUITE)
    add_executable(q512_sharechain_tests
        tests/unit/sharechain_tests.cpp
        src/pool/share_target.cpp
        src/pool/sharechain.cpp
        src/pool/sharechain_protocol.cpp)
    target_link_libraries(q512_sharechain_tests PRIVATE q512_core)
    add_test(NAME q512_sharechain_tests COMMAND q512_sharechain_tests)
endif()

# These two drive q512d, q512-p2q512 and the miner as child processes with
# fork/exec/prctl, so they are POSIX-only. The pool code itself builds and its
# unit coverage (q512_sharechain_tests) runs on Windows.
if(Q512_BUILD_TEST_SUITE AND NOT WIN32)
    add_executable(q512_p2q512_external_miner_tests
        tests/integration/p2q512_external_miner_tests.cpp
        src/pool/stratum_protocol.cpp
        src/miner/rpc_client.cpp)
    target_link_libraries(q512_p2q512_external_miner_tests PRIVATE q512_core)
    add_dependencies(q512_p2q512_external_miner_tests q512d q512-p2q512 q512-reference-miner)
    add_test(NAME q512_p2q512_external_miner_tests
        COMMAND q512_p2q512_external_miner_tests
            $<TARGET_FILE:q512d> $<TARGET_FILE:q512-p2q512>
            $<TARGET_FILE:q512-reference-miner>)
    set_tests_properties(q512_p2q512_external_miner_tests PROPERTIES LABELS "integration;mining")

    add_executable(q512_p2q512_sharechain_integration_tests
        tests/integration/p2q512_sharechain_integration_tests.cpp
        src/pool/share_target.cpp
        src/pool/sharechain.cpp
        src/pool/sharechain_protocol.cpp
        src/pool/stratum_protocol.cpp
        src/miner/miner.cpp
        src/miner/rpc_client.cpp)
    target_link_libraries(q512_p2q512_sharechain_integration_tests PRIVATE q512_core)
    add_dependencies(q512_p2q512_sharechain_integration_tests q512d q512-p2q512)
    add_test(NAME q512_p2q512_sharechain_integration_tests
        COMMAND q512_p2q512_sharechain_integration_tests
            $<TARGET_FILE:q512d> $<TARGET_FILE:q512-p2q512>)
    set_tests_properties(q512_p2q512_sharechain_integration_tests PROPERTIES
        LABELS "integration;mining;p2q512")
elseif(Q512_BUILD_TEST_SUITE)
    message(STATUS "q512_p2q512_external_miner_tests, q512_p2q512_sharechain_integration_tests: POSIX-only (fork/exec/prctl process harness); not built on Windows")
endif()

# Measurement tool (not a test); pins threads with Linux sched_setaffinity.
if(Q512_BUILD_TEST_SUITE AND NOT WIN32)
    add_executable(q512_randomx_scaling_measurement
        tests/tools/randomx_scaling_measurement.cpp)
    target_link_libraries(q512_randomx_scaling_measurement PRIVATE q512_core)
elseif(Q512_BUILD_TEST_SUITE)
    message(STATUS "q512_randomx_scaling_measurement: Linux-only tool (CPU affinity); not built on Windows")
endif()

add_executable(q512-wallet
    src/wallet_cli/main.cpp
    src/wallet_cli/wallet_cli.cpp
    src/miner/rpc_client.cpp)
target_link_libraries(q512-wallet PRIVATE q512_core)

if(Q512_ENABLE_AGENT_SAFE)
    add_executable(q512-wallet-agent
        src/wallet_agent/main.cpp
        src/wallet/agent_safe_submission.cpp
        src/wallet_cli/wallet_cli.cpp
        src/miner/rpc_client.cpp)
    target_link_libraries(q512-wallet-agent PRIVATE q512_core)
endif()

if(Q512_BUILD_TEST_SUITE)
    add_executable(q512_miner_tests
        tests/unit/miner_tests.cpp
        src/miner/miner.cpp)
    target_link_libraries(q512_miner_tests PRIVATE q512_core)
    add_test(NAME q512_miner_tests COMMAND q512_miner_tests)
endif()

if(Q512_BUILD_TESTS AND NOT Q512_ENABLE_PROVISIONAL_MAINNET)
    enable_testing()
    add_test(
        NAME q512_production_help_tests
        COMMAND ${CMAKE_COMMAND}
            -DQ512D=$<TARGET_FILE:q512d>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/production_help_test.cmake
    )
    add_test(
        NAME q512_production_launch_tests
        COMMAND ${CMAKE_COMMAND}
            -DQ512D=$<TARGET_FILE:q512d>
            -DDATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/production-launch-test-data
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/production_launch_test.cmake
    )
    set_tests_properties(q512_production_help_tests q512_production_launch_tests
        PROPERTIES LABELS "fast;normal;checkpoint")
endif()

add_executable(q512_node_db_tests tests/unit/node_db_tests.cpp)
target_link_libraries(q512_node_db_tests PRIVATE q512_core)
add_test(NAME q512_node_db_tests COMMAND q512_node_db_tests)

add_executable(q512_db_read_classification_tests
    tests/unit/db_read_classification_tests.cpp)
target_link_libraries(q512_db_read_classification_tests PRIVATE q512_core)
add_test(
    NAME q512_db_read_classification_tests
    COMMAND q512_db_read_classification_tests)

add_executable(q512_db_corruption_tests
    tests/unit/db_corruption_tests.cpp)
target_link_libraries(q512_db_corruption_tests PRIVATE q512_core)
add_test(NAME q512_db_corruption_tests COMMAND q512_db_corruption_tests)

add_executable(q512_block_persistence_tests tests/unit/block_persistence_tests.cpp)
target_link_libraries(q512_block_persistence_tests PRIVATE q512_core)
add_test(NAME q512_block_persistence_tests COMMAND q512_block_persistence_tests)

add_executable(q512_block_reorg_persistence_tests tests/unit/block_reorg_persistence_tests.cpp)
target_link_libraries(q512_block_reorg_persistence_tests PRIVATE q512_core)
add_test(NAME q512_block_reorg_persistence_tests COMMAND q512_block_reorg_persistence_tests)

add_executable(q512_db_write_atomicity_tests
    tests/unit/db_write_atomicity_tests.cpp)
target_link_libraries(q512_db_write_atomicity_tests PRIVATE q512_core)
target_link_options(q512_db_write_atomicity_tests PRIVATE
    "-Wl,--wrap=mdb_put"
    "-Wl,--wrap=mdb_txn_commit")
add_test(NAME q512_db_write_atomicity_tests COMMAND q512_db_write_atomicity_tests)

add_executable(q512_block_template_rpc_tests tests/unit/block_template_rpc_tests.cpp)
target_link_libraries(q512_block_template_rpc_tests PRIVATE q512_core)
add_test(NAME q512_block_template_rpc_tests COMMAND q512_block_template_rpc_tests)

add_executable(q512_rpc_lifecycle_tests tests/unit/rpc_lifecycle_tests.cpp)
target_link_libraries(q512_rpc_lifecycle_tests PRIVATE q512_core)
add_test(NAME q512_rpc_lifecycle_tests COMMAND q512_rpc_lifecycle_tests)

add_executable(q512_mempool_tests tests/unit/mempool_tests.cpp)
target_link_libraries(q512_mempool_tests PRIVATE q512_core)
add_test(NAME q512_mempool_tests COMMAND q512_mempool_tests)

add_executable(q512_p2p_integration_tests tests/unit/p2p_integration_tests.cpp)
target_link_libraries(q512_p2p_integration_tests PRIVATE q512_core)
add_test(NAME q512_p2p_integration_tests COMMAND q512_p2p_integration_tests)

add_executable(q512_p2p_sync_integration_tests tests/unit/p2p_sync_integration_tests.cpp)
target_link_libraries(q512_p2p_sync_integration_tests PRIVATE q512_core)
add_test(NAME q512_p2p_sync_integration_tests COMMAND q512_p2p_sync_integration_tests)

add_executable(q512_p2p_tip_following_tests tests/unit/p2p_tip_following_tests.cpp)
target_link_libraries(q512_p2p_tip_following_tests PRIVATE q512_core)
add_test(NAME q512_p2p_tip_following_tests COMMAND q512_p2p_tip_following_tests)

add_executable(q512_p2p_fork_reorg_integration_tests tests/unit/p2p_fork_reorg_integration_tests.cpp)
target_link_libraries(q512_p2p_fork_reorg_integration_tests PRIVATE q512_core)
add_test(NAME q512_p2p_fork_reorg_integration_tests COMMAND q512_p2p_fork_reorg_integration_tests)

add_executable(q512_p2p_launch_mesh_stress_tests tests/unit/p2p_launch_mesh_stress_tests.cpp)
target_link_libraries(q512_p2p_launch_mesh_stress_tests PRIVATE q512_core)
add_test(NAME q512_p2p_launch_mesh_stress_tests COMMAND q512_p2p_launch_mesh_stress_tests)

add_executable(q512_p2p_ipv6_integration_tests tests/unit/p2p_ipv6_integration_tests.cpp)
target_link_libraries(q512_p2p_ipv6_integration_tests PRIVATE q512_core)
add_test(NAME q512_p2p_ipv6_integration_tests COMMAND q512_p2p_ipv6_integration_tests)
set_tests_properties(q512_p2p_ipv6_integration_tests PROPERTIES SKIP_RETURN_CODE 77)

add_executable(q512_p2p_limits_tests tests/unit/p2p_limits_tests.cpp)
target_link_libraries(q512_p2p_limits_tests PRIVATE q512_core)
add_test(NAME q512_p2p_limits_tests COMMAND q512_p2p_limits_tests)
add_executable(q512_p2p_eviction_tests tests/unit/p2p_eviction_tests.cpp)
target_link_libraries(q512_p2p_eviction_tests PRIVATE q512_core)
add_test(NAME q512_p2p_eviction_tests COMMAND q512_p2p_eviction_tests)
set_tests_properties(q512_p2p_eviction_tests PROPERTIES TIMEOUT 60)

add_executable(q512_p2p_transaction_gating_tests tests/unit/p2p_transaction_gating_tests.cpp)
target_link_libraries(q512_p2p_transaction_gating_tests PRIVATE q512_core)
add_test(NAME q512_p2p_transaction_gating_tests COMMAND q512_p2p_transaction_gating_tests)

add_executable(q512_p2p_soak_tests tests/unit/p2p_soak_tests.cpp)
target_link_libraries(q512_p2p_soak_tests PRIVATE q512_core)
add_test(NAME q512_p2p_soak_ipv4_tests COMMAND q512_p2p_soak_tests ipv4)
add_test(NAME q512_p2p_soak_ipv6_tests COMMAND q512_p2p_soak_tests ipv6)
set_tests_properties(q512_p2p_soak_ipv6_tests PROPERTIES SKIP_RETURN_CODE 77)

add_executable(q512_address_tests tests/unit/address_tests.cpp)
target_link_libraries(q512_address_tests PRIVATE q512_core)
add_test(NAME q512_address_tests COMMAND q512_address_tests)

add_executable(q512_wallet_tests tests/unit/wallet_tests.cpp)
target_link_libraries(q512_wallet_tests PRIVATE q512_core)
add_test(NAME q512_wallet_tests COMMAND q512_wallet_tests)

add_executable(q512_wallet_atomic_write_tests tests/unit/wallet_atomic_write_tests.cpp)
target_link_libraries(q512_wallet_atomic_write_tests PRIVATE q512_core)
add_test(NAME q512_wallet_atomic_write_tests COMMAND q512_wallet_atomic_write_tests)

add_executable(q512_wallet_e2e_tests tests/unit/wallet_e2e_tests.cpp)
target_link_libraries(q512_wallet_e2e_tests PRIVATE q512_core)
add_test(NAME q512_wallet_e2e_tests COMMAND q512_wallet_e2e_tests)

add_executable(q512_wallet_scan_rpc_tests tests/unit/wallet_scan_rpc_tests.cpp)
target_link_libraries(q512_wallet_scan_rpc_tests PRIVATE q512_core)
add_test(NAME q512_wallet_scan_rpc_tests COMMAND q512_wallet_scan_rpc_tests)

add_executable(q512_wallet_cli_tests
    tests/unit/wallet_cli_tests.cpp
    src/wallet_cli/wallet_cli.cpp)
target_link_libraries(q512_wallet_cli_tests PRIVATE q512_core)
add_test(NAME q512_wallet_cli_tests COMMAND q512_wallet_cli_tests)

add_executable(q512_wallet_cli_cargo_tests
    tests/unit/wallet_cli_cargo_tests.cpp
    src/wallet_cli/wallet_cli.cpp)
target_link_libraries(q512_wallet_cli_cargo_tests PRIVATE q512_core)
add_test(NAME q512_wallet_cli_cargo_tests COMMAND q512_wallet_cli_cargo_tests)

add_executable(q512_wallet_reorg_rescan_tests
    tests/unit/wallet_reorg_rescan_tests.cpp
    src/wallet_cli/wallet_cli.cpp)
target_link_libraries(q512_wallet_reorg_rescan_tests PRIVATE q512_core)
add_test(NAME q512_wallet_reorg_rescan_tests COMMAND q512_wallet_reorg_rescan_tests)

add_executable(q512_agent_safe_wallet_tests tests/unit/agent_safe_wallet_tests.cpp)
target_link_libraries(q512_agent_safe_wallet_tests PRIVATE q512_core)
add_test(NAME q512_agent_safe_wallet_tests COMMAND q512_agent_safe_wallet_tests)

add_executable(q512_agent_safe_submission_ambiguity_tests
    tests/unit/agent_safe_submission_ambiguity_tests.cpp
    src/wallet/agent_safe_submission.cpp
    src/wallet_cli/wallet_cli.cpp
    src/miner/rpc_client.cpp)
target_link_libraries(q512_agent_safe_submission_ambiguity_tests PRIVATE q512_core)
add_test(NAME q512_agent_safe_submission_ambiguity_tests COMMAND q512_agent_safe_submission_ambiguity_tests)

add_executable(q512_agent_safe_adapter_tests tests/unit/agent_safe_adapter_tests.cpp)
target_link_libraries(q512_agent_safe_adapter_tests PRIVATE q512_core)
add_test(NAME q512_agent_safe_adapter_tests COMMAND q512_agent_safe_adapter_tests)

add_executable(q512_agent_safe_proposal_capacity_tests tests/unit/agent_safe_proposal_capacity_tests.cpp)
target_link_libraries(q512_agent_safe_proposal_capacity_tests PRIVATE q512_core)
add_test(NAME q512_agent_safe_proposal_capacity_tests COMMAND q512_agent_safe_proposal_capacity_tests)

add_executable(q512_agent_safe_state_persistence_tests tests/unit/agent_safe_state_persistence_tests.cpp)
target_link_libraries(q512_agent_safe_state_persistence_tests PRIVATE q512_core)
add_test(NAME q512_agent_safe_state_persistence_tests COMMAND q512_agent_safe_state_persistence_tests)

add_executable(q512_authorization_artifact_tests tests/unit/authorization_artifact_tests.cpp)
target_link_libraries(q512_authorization_artifact_tests PRIVATE q512_core)
add_test(NAME q512_authorization_artifact_tests COMMAND q512_authorization_artifact_tests)

add_executable(q512_agent_safe_ipc_tests tests/unit/agent_safe_ipc_tests.cpp)
target_link_libraries(q512_agent_safe_ipc_tests PRIVATE q512_core)
add_test(NAME q512_agent_safe_ipc_tests COMMAND q512_agent_safe_ipc_tests)

add_executable(q512_agent_safe_cargo_read_tests tests/unit/agent_safe_cargo_read_tests.cpp)
target_link_libraries(q512_agent_safe_cargo_read_tests PRIVATE q512_core)
add_test(NAME q512_agent_safe_cargo_read_tests COMMAND q512_agent_safe_cargo_read_tests)

# Runs the real q512-wallet-agent: --unlock / --password-fd, cargo.read and the
# refusals at start. Unix only (fork/exec); the Windows agent is checked by hand under Wine.
if(Q512_ENABLE_AGENT_SAFE AND NOT WIN32)
add_executable(q512_agent_unlock_process_tests tests/unit/agent_unlock_process_tests.cpp)
target_link_libraries(q512_agent_unlock_process_tests PRIVATE q512_core)
target_compile_definitions(q512_agent_unlock_process_tests PRIVATE Q512_AGENT_BIN="$<TARGET_FILE:q512-wallet-agent>")
add_dependencies(q512_agent_unlock_process_tests q512-wallet-agent)
add_test(NAME q512_agent_unlock_process_tests COMMAND q512_agent_unlock_process_tests)
endif()

add_executable(q512_agent_safe_transport_tests tests/unit/agent_safe_transport_tests.cpp)
target_link_libraries(q512_agent_safe_transport_tests PRIVATE q512_core)
add_test(NAME q512_agent_safe_transport_tests COMMAND q512_agent_safe_transport_tests)

# agent_safe_ipc_lifecycle_tests drives the AF_UNIX transport directly (raw sockets, fork,
# symlinks/modes on the socket path). The Windows named-pipe transport is
# covered by q512_agent_safe_transport_tests instead.
if(NOT WIN32)
add_executable(q512_agent_safe_ipc_lifecycle_tests tests/unit/agent_safe_ipc_lifecycle_tests.cpp)
target_link_libraries(q512_agent_safe_ipc_lifecycle_tests PRIVATE q512_core)
add_test(NAME q512_agent_safe_ipc_lifecycle_tests COMMAND q512_agent_safe_ipc_lifecycle_tests)
else()
    message(STATUS "q512_agent_safe_ipc_lifecycle_tests: AF_UNIX-only; Windows pipe transport is tested by q512_agent_safe_transport_tests")
endif()

# agent_safe_ipc_client_tests drives the AF_UNIX transport directly (raw sockets, fork,
# symlinks/modes on the socket path). The Windows named-pipe transport is
# covered by q512_agent_safe_transport_tests instead.
if(NOT WIN32)
add_executable(q512_agent_safe_ipc_client_tests tests/unit/agent_safe_ipc_client_tests.cpp)
target_link_libraries(q512_agent_safe_ipc_client_tests PRIVATE q512_core)
add_test(NAME q512_agent_safe_ipc_client_tests COMMAND q512_agent_safe_ipc_client_tests)
else()
    message(STATUS "q512_agent_safe_ipc_client_tests: AF_UNIX-only; Windows pipe transport is tested by q512_agent_safe_transport_tests")
endif()

if(Q512_BUILD_TEST_SUITE)
    function(q512_label_tests labels)
        foreach(test_name IN LISTS ARGN)
            set_tests_properties(${test_name} PROPERTIES LABELS "${labels}")
        endforeach()
    endfunction()

    q512_label_tests("fast;normal;checkpoint"
        q512_core_tests
        q512_serialization_tests
        q512_subsidy_tests
        q512_freeze_readiness_tests
        q512_endpoint_tests
        q512_address_tests
    )

    q512_label_tests("fast;normal;crypto;checkpoint"
        q512_encryption_tests
        q512_transaction_crypto_tests
        q512_transaction_validation_tests
        q512_utxo_tests
    )

    q512_label_tests("normal;crypto;checkpoint"
        q512_block_tests
        q512_chain_tests
        q512_checkpoint_tests
        q512_header_cache_tests
        q512_header_cache_sync_tests
        q512_subver_tests
        q512_p2p_patience_tests
        q512_pow_tests
        q512_monetary_safety_tests
        q512_consensus_hardening_tests
        q512_wallet_tests
        q512_wallet_e2e_tests
        q512_wallet_scan_rpc_tests
        q512_wallet_cli_tests
        q512_miner_tests
    )

    q512_label_tests("normal;checkpoint"
        q512_sync_tests
        q512_chain_exception_safety_tests
    )

    q512_label_tests("normal;integration;checkpoint"
        q512_activation_tests
        q512_node_db_tests
        q512_db_read_classification_tests
        q512_db_corruption_tests
    )

    q512_label_tests("normal;integration;crypto;checkpoint"
        q512_block_template_rpc_tests
        q512_mempool_tests
    )

    q512_label_tests("crypto;checkpoint"
        q512_consensus_freeze_blocker_tests
        q512_chainstate_scalability_tests
    )

    q512_label_tests("integration;checkpoint"
        q512_network_identity_tests
        q512_block_persistence_tests
        q512_block_reorg_persistence_tests
        q512_db_write_atomicity_tests
        q512_p2p_integration_tests
        q512_p2p_sync_integration_tests
        q512_p2p_fork_reorg_integration_tests
        q512_p2p_tip_following_tests
        q512_p2p_ipv6_integration_tests
    )

    q512_label_tests("soak;checkpoint"
        q512_p2p_soak_ipv4_tests
        q512_p2p_soak_ipv6_tests
    )

endif()

if(Q512_BUILD_GUI)
    find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network)

    add_executable(q512_gui
        src/gui/main.cpp
        src/gui/mainwindow.cpp
        src/gui/mainwindow.hpp
        src/gui/wallet_agent_bridge.cpp
        src/gui/wallet_agent_bridge.hpp
        src/gui/wallet_agent_transaction_bridge.cpp
        src/gui/wallet_agent_transaction_bridge.hpp
    )

    target_link_libraries(q512_gui PRIVATE
        q512_core
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
    )

    set_target_properties(q512_gui PROPERTIES OUTPUT_NAME q512-qt AUTOMOC ON)

    if(Q512_BUILD_TEST_SUITE)
        add_executable(q512_wallet_agent_bridge_tests
            tests/unit/wallet_agent_bridge_tests.cpp
            src/gui/wallet_agent_bridge.cpp
            src/gui/wallet_agent_bridge.hpp)
        target_link_libraries(q512_wallet_agent_bridge_tests PRIVATE q512_core Qt6::Core)
        set_target_properties(q512_wallet_agent_bridge_tests PROPERTIES AUTOMOC ON)
        add_test(NAME q512_wallet_agent_bridge_tests COMMAND q512_wallet_agent_bridge_tests)
        add_executable(q512_wallet_agent_transaction_bridge_tests
            tests/unit/wallet_agent_transaction_bridge_tests.cpp
            src/gui/wallet_agent_transaction_bridge.cpp
            src/gui/wallet_agent_transaction_bridge.hpp)
        target_link_libraries(q512_wallet_agent_transaction_bridge_tests PRIVATE q512_core Qt6::Core)
        set_target_properties(q512_wallet_agent_transaction_bridge_tests PROPERTIES AUTOMOC ON)
        add_test(NAME q512_wallet_agent_transaction_bridge_tests COMMAND q512_wallet_agent_transaction_bridge_tests)
        add_executable(q512_gui_fee_priority_tests
            tests/unit/gui_fee_priority_tests.cpp
            src/gui/mainwindow.cpp
            src/gui/mainwindow.hpp
            src/gui/wallet_agent_bridge.cpp
            src/gui/wallet_agent_bridge.hpp
            src/gui/wallet_agent_transaction_bridge.cpp
            src/gui/wallet_agent_transaction_bridge.hpp)
        target_link_libraries(q512_gui_fee_priority_tests PRIVATE q512_core Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network)
        set_target_properties(q512_gui_fee_priority_tests PROPERTIES AUTOMOC ON)
        add_test(NAME q512_gui_fee_priority_tests COMMAND q512_gui_fee_priority_tests)
        set_tests_properties(q512_gui_fee_priority_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
endif()

# ---------------------------------------------------------------------------
# q512-gui: Dear ImGui desktop wallet on SDL2's 2D renderer. Builds as a
# static Windows .exe (MinGW) and a static musl Linux binary (X11 only).
# ---------------------------------------------------------------------------
option(Q512_BUILD_WALLET_GUI "Build q512-gui (Dear ImGui + SDL2 desktop wallet)" OFF)

set(Q512_WALLET_GUI_LOGIC_SOURCES
    src/wallet_gui/text_edit.cpp
    src/wallet_gui/backend.cpp
    src/wallet_gui/platform.cpp
    src/wallet_cli/wallet_cli.cpp
    src/miner/rpc_client.cpp)

if(Q512_BUILD_WALLET_GUI)
    find_package(SDL2 CONFIG REQUIRED)
    add_library(q512_imgui STATIC
        third_party/imgui/imgui.cpp
        third_party/imgui/imgui_demo.cpp
        third_party/imgui/imgui_draw.cpp
        third_party/imgui/imgui_tables.cpp
        third_party/imgui/imgui_widgets.cpp
        third_party/imgui/backends/imgui_impl_sdl2.cpp
        third_party/imgui/backends/imgui_impl_sdlrenderer2.cpp)
    target_include_directories(q512_imgui PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)
    target_compile_definitions(q512_imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
    # Release packages link SDL2 statically (contrib/gui/build-gui-deps.sh);
    # a local developer build may use the system's shared SDL2 instead.
    if(TARGET SDL2::SDL2-static)
        set(Q512_SDL2_TARGET SDL2::SDL2-static)
    else()
        set(Q512_SDL2_TARGET SDL2::SDL2)
    endif()
    target_link_libraries(q512_imgui PUBLIC ${Q512_SDL2_TARGET})

    set(Q512_GUI_SOURCES
        src/wallet_gui/main.cpp
        src/wallet_gui/fast_render.cpp
        src/wallet_gui/app.cpp
        src/wallet_gui/theme.cpp
        ${Q512_WALLET_GUI_LOGIC_SOURCES})
    if(WIN32)
        list(APPEND Q512_GUI_SOURCES src/wallet_gui/q512-gui.rc)
    endif()
    add_executable(q512-gui ${Q512_GUI_SOURCES})
    target_link_libraries(q512-gui PRIVATE q512_core q512_imgui)
    if(WIN32)
        set_target_properties(q512-gui PROPERTIES WIN32_EXECUTABLE TRUE)
        target_link_libraries(q512-gui PRIVATE SDL2::SDL2main comdlg32 shell32)
    elseif(Q512_SDL2_TARGET STREQUAL "SDL2::SDL2-static")
        # Static libX11 needs libxcb and libXau after it on the link line.
        find_library(Q512_XCB_LIBRARY NAMES libxcb.a xcb)
        find_library(Q512_XAU_LIBRARY NAMES libXau.a Xau)
        foreach(lib IN ITEMS Q512_XCB_LIBRARY Q512_XAU_LIBRARY)
            if(${lib})
                set_property(TARGET SDL2::SDL2-static APPEND PROPERTY
                    INTERFACE_LINK_LIBRARIES ${${lib}})
            endif()
        endforeach()
    endif()
endif()

if(Q512_BUILD_TEST_SUITE)
    add_executable(q512_wallet_gui_logic_tests
        tests/unit/wallet_gui_logic_tests.cpp
        ${Q512_WALLET_GUI_LOGIC_SOURCES})
    target_link_libraries(q512_wallet_gui_logic_tests PRIVATE q512_core)
    if(WIN32)
        target_link_libraries(q512_wallet_gui_logic_tests PRIVATE comdlg32 shell32)
    endif()
    add_test(NAME q512_wallet_gui_logic_tests COMMAND q512_wallet_gui_logic_tests)
    set_tests_properties(q512_wallet_gui_logic_tests PROPERTIES LABELS "normal;crypto;checkpoint")

    if(NOT WIN32)
        add_executable(q512_wallet_gui_selfsend_tests
            tests/integration/wallet_gui_selfsend_tests.cpp
            src/miner/rpc_client.cpp
            ${Q512_WALLET_GUI_LOGIC_SOURCES})
        target_link_libraries(q512_wallet_gui_selfsend_tests PRIVATE q512_core)
        add_dependencies(q512_wallet_gui_selfsend_tests q512d q512-miner)
        add_test(NAME q512_wallet_gui_selfsend_tests
            COMMAND q512_wallet_gui_selfsend_tests
                $<TARGET_FILE:q512d> $<TARGET_FILE:q512-miner>)
        set_tests_properties(q512_wallet_gui_selfsend_tests PROPERTIES
            LABELS "integration;crypto;mining" TIMEOUT 1500)
    endif()
endif()

add_executable(q512_p2p_transaction_relay_load_tests tests/unit/p2p_transaction_relay_load_tests.cpp)
target_link_libraries(q512_p2p_transaction_relay_load_tests PRIVATE q512_core)
add_test(NAME q512_p2p_transaction_relay_load_tests COMMAND q512_p2p_transaction_relay_load_tests)
