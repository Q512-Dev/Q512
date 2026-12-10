# Chained cargo

Splits a payload into ≤512-byte cargo parts. Each part starts with a small
header that links it to the previous part by SHA-256:

    "Q5CH" | version:u8 (1) | index:u16le | total:u16le | prev_sha256:32 | body

Header is 41 bytes, so each part carries up to 471 body bytes (one cargo file
named `chain.bin`; the Q5C1 pack header and file entry use 5 + 3 + 9 bytes
more, so `chain.py` sizes the body at 454 bytes).
`prev_sha256` is the SHA-256 of the previous *whole part* (all zeros for part 0).
The receiver checks every link and refuses gaps, reorders, or substitutions.

    python3 chain.py split big.txt parts/      # writes parts/part-000.bin ...
    # send each part as its own cargo tx, in order
    python3 chain.py join received/*/chain.bin -o big.txt

Transport order doesn't matter: `join` sorts by index and checks the hashes.
