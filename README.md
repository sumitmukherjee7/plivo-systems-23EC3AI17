# Real-Time Transport Protocol

This project implements a custom UDP-based reliable transport protocol optimized for real-time media delivery. The goal is to achieve minimal playout delay across a high-latency, lossy, and jittery relay network while keeping the deadline miss rate strictly below 1% and the bandwidth overhead below 2.0x.

## Architecture

The system uses a harness-driven model:
* `sender.c`: Ingests media frames from the player and forwards them to the relay using a custom protocol.
* `receiver.c`: Receives custom protocol packets from the relay, recovers lost frames, and forwards them to the player.
* **Relay**: A simulated network that applies jitter, delay, and up to 5% packet loss (simulating a degraded link).

## Features

* **Dual Overlapping Forward Error Correction (FEC)**: 
  * Uses a `K=2` XOR parity strategy with two independent overlapping tracks.
  * **Regular Track**: Parity computed over pairs `(0,1), (2,3), (4,5)`.
  * **Shifted Track**: Parity computed over overlapping pairs `(1,2), (3,4), (5,6)`.
  * Provides massive resilience against burst losses where standard K=2 fails, while keeping bandwidth overhead < 2.0x.
* **Gap-Based NACK Retransmissions**: 
  * The receiver detects gaps in sequence numbers and sends 5-byte NACK feedback packets.
  * The sender maintains a 4096-frame circular history buffer to re-inject missing packets on demand.
* **Low-Overhead Wire Format**: 
  * Custom highly-packed UDP payloads mapping Data (165 bytes), Parity (166 bytes), and NACK (5 bytes).

## Minimum Valid Playout Delays

Through extensive tuning against the test harness profiles, the minimum delays to maintain < 1% deadline misses are:
* **Profile A (Mild jitter, 1% loss)**: `45 ms`
* **Profile B (High jitter, 5% loss)**: `80 ms`

## Usage

1. **Build the binaries**:
   ```bash
   make clean && make
   ```

2. **Run tests using the harness**:
   ```bash
   # Test Profile A
   python3 run.py --profile profiles/A.json --delay_ms 45 --seed 1
   
   # Test Profile B
   python3 run.py --profile profiles/B.json --delay_ms 80 --seed 1
   ```

## Deliverables

* `sender.c` / `receiver.c` - Core implementation.
* `Makefile` - Build instructions.
* `SUMMARY.html` - Visual report of the optimal delays.
* `RUNLOG.md` - Raw experiment results during tuning.
* `NOTES.md` - Detailed breakdown of the dual FEC architecture.
