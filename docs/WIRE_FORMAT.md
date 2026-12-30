# SimpleGo Wire Format Specification

Complete wire format documentation for the SimpleX SMP protocol.

---

## Overview

This document describes the binary encoding format used by SimpleGo.

### Versions

There are four version numbers, each with its own range. The code is the reference; the values here were compared with it in Phone 39.

| Version | What SimpleGo writes | Where it is set |
|---------|----------------------|-----------------|
| SMP transport | the highest common version of 15 to 23, agreed per connection | `SMP_CLIENT_VERSION_MIN`, `_MAX` (`smp_types.h`) |
| SMP client: `clientVersion` of a queue, `phVersion` of a message envelope | 4 | `SMP_CLIENT_VERSION_QUEUE_INFO` (`smp_cmd.h`) |
| Agent: `agentVersion` | 8; in a confirmation at most the peer's highest (6 to 8 are supported) | `SMP_AGENT_VERSION_MIN`, `_MAX` (`smp_types.h`) |
| End to end: `e2eVersion`, `ehVersion`, `msgMaxVersion` | 3 | `smp_x448.c`, `smp_ratchet.c` |

---

## Length Encoding Strategies

| Strategy | Usage | Format |
|----------|-------|--------|
| Standard | Fields <= 254 bytes | 1 byte containing length |
| Large | Fields > 254 bytes | 0xFF + Word16 BE |
| Tail | Last field in structure | No prefix |

Important: Adding a length prefix to a Tail field causes parsing errors.

---

## Numeric Encodings

### Word16 (Big Endian)

2 bytes, most significant byte first.

| Value | Encoding |
|-------|----------|
| 0 | 0x00 0x00 |
| 1 | 0x00 0x01 |
| 256 | 0x01 0x00 |

### Word32 (Big Endian)

4 bytes, most significant byte first.

---

## AgentConfirmation Message

| Offset | Size | Field | Encoding | Value |
|--------|------|-------|----------|-------|
| 0 | 2 | agentVersion | Word16 BE | 8 (at most the peer's highest) |
| 2 | 1 | type | ASCII | C (0x43) |
| 3 | 1 | maybeE2E | ASCII | 1 (0x31) |
| 4 | 2 | e2eVersion | Word16 BE | 3 |
| 6 | 1 | key1Len | 1 byte | 68 (0x44) |
| 7 | 68 | key1 | X448 SPKI | Our ratchet key |
| 75 | 1 | key2Len | 1 byte | 68 (0x44) |
| 76 | 68 | key2 | X448 SPKI | Our ephemeral key |
| 144 | 1 | kem | ASCII | 0 (0x30): no KEM key |
| 145 | REST | encConnInfo | Tail | Encrypted info |

Total header: 145 bytes. The accepting side's confirmation has maybeE2E 0 (0x30) and no key fields.
Padding target: 14832 bytes

---

## EncRatchetMessage

Version 3. The lengths are for a header without a post-quantum key; with one the encrypted header is padded to 2310 bytes instead of 88.

| Offset | Size | Field | Encoding |
|--------|------|-------|----------|
| 0 | 2 | emHeaderLen | Word16 BE (124) |
| 2 | 124 | emHeader | EncMessageHeader |
| 126 | 16 | emAuthTag | Raw bytes |
| 142 | REST | emBody | Tail |

---

## EncMessageHeader (124 bytes)

| Offset | Size | Field | Encoding |
|--------|------|-------|----------|
| 0 | 2 | ehVersion | Word16 BE (3) |
| 2 | 16 | ehIV | Raw bytes |
| 18 | 16 | ehAuthTag | Raw bytes |
| 34 | 2 | ehBodyLen | Word16 BE (88) |
| 36 | 88 | ehBody | Encrypted MsgHeader |

Total: 2 + 16 + 16 + 2 + 88 = 124 bytes

---

## MsgHeader (88 bytes)

| Offset | Size | Field | Encoding |
|--------|------|-------|----------|
| 0 | 2 | content length | Word16 BE (80) |
| 2 | 2 | msgMaxVersion | Word16 BE (3) |
| 4 | 1 | dhKeyLen | 1 byte (68) |
| 5 | 68 | msgDHRs | X448 SPKI |
| 73 | 1 | msgKEM | 0 (0x30): none |
| 74 | 4 | msgPN | Word32 BE |
| 78 | 4 | msgNs | Word32 BE |
| 82 | 6 | padding | # (0x23) |

Total: 2 + 2 + 1 + 68 + 1 + 4 + 4 + 6 = 88 bytes

---

## SMPQueueInfo

| Field | Encoding |
|-------|----------|
| clientVersion | Word16 BE (4) |
| hostCount | 1 byte: 2 if an onion host of the relay is known, else 1 |
| host | Length-prefixed string, hostCount times: the public host, then the onion host |
| port | Length-prefixed string |
| keyHash | 1-byte length + 32 bytes |
| senderId | 1-byte length + N bytes |
| dhPublicKey | 1-byte length (44) + X25519 SPKI |
| queueMode | Optional |

### queueMode Encoding

| Value | Encoding |
|-------|----------|
| Nothing | Empty (0 bytes!) |
| Just QMMessaging | M (1 byte): the sender secures the queue (SKEY) |
| Just QMContact | C (1 byte): a contact address |

SimpleGo writes M or nothing. It also reads the older `sndSecure` flag of client version 3 (T as M, F as C).

---

## SPKI Key Formats

### X448 SPKI (68 bytes)

Header: 30 42 30 05 06 03 2b 65 6f 03 39 00 (12 bytes)
+ Raw key (56 bytes)

### X25519 SPKI (44 bytes)

Header: 30 2a 30 05 06 03 2b 65 6e 03 21 00 (12 bytes)
+ Raw key (32 bytes)

---

## Padding Format

Format: [2 bytes: length Word16 BE][content][# padding]

| Message Type | Padded Size |
|--------------|-------------|
| AgentConfirmation | 14832 bytes |
| HELLO | 15840 bytes |

---

## Common Encoding Mistakes

| Mistake | Incorrect | Correct |
|---------|-----------|---------|
| E2E key length | Word16 BE | 1 byte |
| MsgHeader DH key | Word16 BE | 1 byte |
| ehBody length (version 3) | 1 byte | Word16 BE |
| emHeader size (version 3) | 123 bytes | 124 bytes |
| prevMsgHash length | 1 byte | Word16 BE |
| Port encoding | Space char | Length byte |
| smpQueues count | 1 byte | Word16 BE |
| queueMode Nothing | 0 byte | Empty |
| Tail field | With prefix | No prefix |
| rcAD keys | SPKI (68B) | Raw (56B) |
| Payload AAD (version 3) | 235 bytes | 236 bytes (112 + 124) |

---

## References

- SimpleX Protocol: https://github.com/simplex-chat/simplexmq
- Agent Protocol: https://github.com/simplex-chat/simplexmq/blob/stable/protocol/agent-protocol.md

---

## License

AGPL-3.0 - See [LICENSE](https://github.com/IT-and-MORE-Systems/simplego-phone/blob/main/LICENSE)
