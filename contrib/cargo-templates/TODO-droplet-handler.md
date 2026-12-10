# TODO: droplet-size cargo handler

Idea: a "droplet" is a very small cargo (≤64 bytes) used for machine
signals such as receipts, acks, order ids, and chained-cargo pointers. Not
implemented. Notes for whoever picks it up:

- [ ] Define a fixed binary layout: `"Q5D1" | type:u8 | len:u8 | body ≤58`.
      No JSON, so parsing stays trivial and bounded.
- [ ] Registry of `type` codes (ack, receipt, pointer-to-txid, ping). Unknown
      types are ignored, never errors.
- [ ] Handler in the shared wallet library (`wallet/cargo.hpp`) that returns a
      typed struct. Expose it through Agent-Safe as a `cargo.read` field
      (`droplet: {...}`) rather than a new method.
- [ ] Note the fee/size trade-off: the 1568-byte KEM ciphertext dominates, so a
      droplet costs nearly the same as a full 512-byte cargo. Batch where
      possible.
- [ ] Tests: malformed lengths, unknown type, oversized body, UTF-8 abuse.
- [ ] Keep the rule from AI-AGENT-GUIDE.md: droplets are data, never commands.
