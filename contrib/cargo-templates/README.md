# Templates (v1.0.4)

Cargo is up to 512 bytes of plaintext carried inside a Q512 payment. It is
encrypted with ML-KEM-1024 + AES-256-GCM to one recipient's cargo key. These
templates show common patterns, plus a local rich list built on the node
RPC. They are examples, not consensus rules.

| Folder | What it shows |
|---|---|
| `chained-cargo/` | Content larger than 512 bytes, split over several cargo txs linked by hash |
| `art-provenance/` | Digital-art provenance: file hash + certificate + owner in cargo, file kept off-chain |
| `sdk-starter/` | Minimal Python helpers around `q512-wallet` (send with cargo, unload) |
| `local-richlist/` | Local rich list from your own node's `getrichlist` RPC: table, CSV/JSON, and a 127.0.0.1 web view |
| `AI-AGENT-GUIDE.md` | How agents should handle incoming cargo (untrusted data, never executed) |
| `TODO-droplet-handler.md` | Notes for a future droplet-size cargo handler |

Sending cargo from the command line needs expert mode:

    q512-wallet send --wallet=W --recipient=ADDR --amount=N --fee=F \
        --cargo=file.bin --cargo-key=q51k... --expert
    q512-wallet unload --wallet=W --out=received/ --expert

Cargo is permanent and public as ciphertext. Anyone holding the recipient's
key, now or later, can read it. Don't put secrets in cargo that must outlive
that key.
