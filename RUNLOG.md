# Run Log

This log captures the tuning experiments used to find the minimum valid `delay_ms` for both profiles A and B, maintaining a deadline miss rate of ≤ 1% and bandwidth overhead ≤ 2.0x.

## Implementation 1: Simple XOR FEC (K=2)
The initial strategy used a simple XOR parity packet for every 2 data packets (parity over pairs 0-1, 2-3, 4-5).

### Profile A (Mild jitter, 1% loss)
- **100ms**: VALID (1 miss = 0.07%, 1.55x BW)
- **70ms**: VALID (2 misses = 0.13%, 1.55x BW)
- **60ms**: VALID (3 misses = 0.20%, 1.55x BW)
- **50ms**: VALID (12 misses = 0.80%, 1.55x BW)

### Profile B (High jitter, 5% loss)
- **120ms**: INVALID (16 misses = 1.07%, 1.59x BW) - Misses cap exceeded!
- **140ms**: VALID (14 misses = 0.93%, 1.59x BW) - Very close to cap.

The simple K=2 FEC was not robust enough to handle the 5% loss bursts in Profile B, resulting in both the data and its single parity packet frequently dropping together.

---

## Implementation 2: Dual Overlapping XOR FEC
To improve resilience for Profile B without exceeding the 2.0x bandwidth budget, we introduced a "shifted" overlapping parity track.
- **Regular Parity**: covers (0,1), (2,3), (4,5)
- **Shifted Parity**: covers (1,2), (3,4), (5,6)
Shifted parities were capped at 30% of frames to keep overhead safely below 2.0x.

### Profile B (High jitter, 5% loss)
- **120ms**: VALID (6 misses = 0.40%, 1.89x BW) - Massive improvement!
- **100ms**: VALID (7 misses = 0.47%, 1.89x BW)
- **90ms**: VALID (10 misses = 0.67%, 1.89x BW)
- **85ms**: VALID (9 misses = 0.60%, 1.89x BW)
- **80ms**: VALID (15 misses = 1.00%, 1.89x BW) - **Minimum Valid Delay**

### Profile A (Mild jitter, 1% loss)
- **40ms**: INVALID (19 misses = 1.27%, 1.86x BW) - The jitter bound was exceeded.
- **45ms**: VALID (5 misses = 0.33%, 1.86x BW) - **Minimum Valid Delay**

## Final Results Summary
- **Profile A Optimal Delay:** 45ms
- **Profile B Optimal Delay:** 80ms
