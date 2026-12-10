# Digital-art provenance

The artwork never goes on-chain. The cargo holds a small JSON certificate:

```json
{"q5art":1,"title":"...","artist":"...","file_sha256":"<64 hex>","file_size":12345,
 "created":"2026-12-10","edition":"1/1","owner":"<Q512 address>","prev_cert_txid":null}
```

- **Mint:** the artist sends a payment to the first owner with the certificate as cargo.
- **Transfer:** the owner sends a new certificate to the next owner, with
  `prev_cert_txid` pointing at the cargo tx they received. That forms a chain anyone shown
  the certificates can follow.
- **Verify:** hash the file you were given and compare it to `file_sha256`.

Cargo is readable only by its recipient, so provenance is shown by sharing the
certificate (or the decrypted cargo) with a buyer. It is not public by default.
This is a demo convention, not an on-chain ownership rule.

    python3 cert.py make art.png --title "Sunrise" --artist "Me" --owner q5... -o cert.json
    python3 cert.py verify art.png cert.json
