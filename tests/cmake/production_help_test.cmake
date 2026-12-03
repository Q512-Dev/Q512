execute_process(
    COMMAND "${Q512D}" --help
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
)

set(combined "${output}${error}")
if(combined MATCHES "development-allow-provisional-mainnet")
    message(FATAL_ERROR "production help exposes provisional-mainnet bypass")
endif()
if(NOT combined MATCHES "--connect=HOST:PORT")
    message(FATAL_ERROR "q512d help did not run as expected")
endif()
