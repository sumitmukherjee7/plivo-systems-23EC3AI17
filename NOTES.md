# Implementation Notes

## Architecture
The system employs a custom UDP-based protocol communicating through the harness's simulated relay.
- `sender` listens on `47010` (from player), sends to `47001` (to relay), and listens on `47004` (NACK feedback).
- `receiver` listens on `47002` (from relay), sends to `47020` (to player), and sends NACKs to `47003` (to relay).

## FEC Strategy: Dual Overlapping XOR Parity
The core requirement is meeting a strict 1% deadline miss rate on a link with up to 5% loss (Profile B) and high jitter, without a full round-trip available for traditional ARQ before the deadline expires. The bandwidth cap is 2.0x raw.

To solve this, we use a K=2 Forward Error Correction (FEC) scheme with dual overlap:
1. **Regular Track**: Parity computed over pairs `(0,1), (2,3), (4,5)`.
2. **Shifted Track**: Parity computed over overlapping pairs `(1,2), (3,4), (5,6)`.

Because each packet belongs to two distinct parity groups, the loss of any single data packet + one of its parities is still fully recoverable. This provides robust burst-loss resistance compared to standard K=2, while taking only `~1.89x` bandwidth total (well under the 2.0x cap).

## NACK Retransmissions
To handle catastrophic bursts that defeat both FEC tracks, the receiver uses gap-detection to send NACKs back to the sender. If the receiver sees sequence numbers jumping ahead by `NACK_GAP = 2` without the missing frames arriving via FEC, it sends a 5-byte NACK packet. The sender maintains a `4096`-element circular history buffer and re-injects the missing packet as a new DATA frame upon receiving the NACK.

## Protocol Wire Format
To minimize overhead, the packet structures are highly packed:

**DATA Packet (165 bytes)**
- 1 byte: Type (`0x00`)
- 4 bytes: Sequence Number (Network Byte Order)
- 160 bytes: Payload

**PARITY Packet (166 bytes)**
- 1 byte: Type (`0x01`)
- 4 bytes: Base Sequence Number of the FEC group (Network Byte Order)
- 1 byte: K value (size of the group, hardcoded to 2)
- 160 bytes: XOR Payload

**NACK Packet (5 bytes)**
- 1 byte: Type (`0x02`)
- 4 bytes: Missing Sequence Number (Network Byte Order)
