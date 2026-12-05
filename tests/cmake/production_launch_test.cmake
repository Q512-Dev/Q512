# A production q512d must start the frozen mainnet from an empty data
# directory without any development flag.
file(REMOVE_RECURSE "${DATA_DIR}")
file(MAKE_DIRECTORY "${DATA_DIR}")
execute_process(
    COMMAND "${Q512D}" --no-seeds --data-dir=${DATA_DIR} --p2p-port=59212 --rpc-port=59213
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
    TIMEOUT 20
)
file(REMOVE_RECURSE "${DATA_DIR}")
set(combined "${output}${error}")
if(combined MATCHES "refusing|ERROR")
    message(FATAL_ERROR "production q512d refused to start:\n${combined}")
endif()
if(NOT combined MATCHES "genesis persisted" OR NOT combined MATCHES "chain height=0")
    message(FATAL_ERROR "production q512d did not initialize genesis:\n${combined}")
endif()
