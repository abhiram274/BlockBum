include(FetchContent)

FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG        v1.14.0
)

set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(googletest)

include(GoogleTest)

add_executable(blockbum_tests
    unit/test_version.cpp
    unit/test_interfaces.cpp
    unit/test_blockchain.cpp
    unit/test_p2p_network.cpp
    unit/test_wallet.cpp
    unit/test_messaging.cpp
    unit/test_content_sharing.cpp
    unit/test_community.cpp
    unit/test_token_ledger.cpp
    unit/test_security_reliability.cpp
    unit/test_permissionless_consensus.cpp
    unit/test_protocol_vectors.cpp
    unit/test_global_p2p_network.cpp
    unit/test_scalability_benchmarks.cpp
    unit/test_messaging_storage_infrastructure.cpp
    unit/test_economic_infrastructure.cpp
    unit/test_governance.cpp
    unit/test_developer_ecosystem.cpp
    unit/test_application_ecosystem.cpp
    unit/test_block_production.cpp
    unit/test_hd_wallet_recovery.cpp
    unit/test_wallet_vault_recovery.cpp
)

target_link_libraries(blockbum_tests PRIVATE
    blockbum_core
    blockbum_crypto
    blockbum_storage
    blockbum_network
    blockbum_messaging
    blockbum_content
    blockbum_community
    GTest::gtest_main
)

if(WIN32)
    target_link_libraries(blockbum_tests PRIVATE ws2_32)
endif()

blockbum_set_compiler_warnings(blockbum_tests)

gtest_discover_tests(blockbum_tests)
