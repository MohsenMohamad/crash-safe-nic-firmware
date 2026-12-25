# Transmit bandwidth

The device has one rate limiter per TX queue and no scheduler. The firmware sets
the limits once per period so that queues share the link by policy.

A hardware scheduler can serve another queue as soon as one is idle. This
controller reacts only at its next period and must not be described as equal to
it. It exists because the modeled device has no scheduler.

## Policy

One entry per TX queue `i`, rates in kbit/s, 32-bit.

| Field | Meaning | Default |
| --- | --- | ---: |
| `min` m | Guaranteed when the queue wants it | 0 |
| `max` x | Upper limit. `0xFFFFFFFF` means none | `0xFFFFFFFF` |
| `weight` w | Share of the bandwidth above the guarantees, 1–255 | 1 |

`C` is LINK_RATE. `f = floor(C / 1024)` is a floor that lets an idle queue start
sending before the next period. The reserve of queue `i` is s = max(m, f).

- **QOS-01** A policy is accepted only if Σs ≤ C, x ≥ s and 1 ≤ w ≤ 255 for every one of the `P` queues.
- **QOS-02** A policy applies to all queues at once or not at all.
- **QOS-03** If the current link rate makes Σs > C, each reserve becomes f + floor((s − f)(C − P·f) / Σ(s − f)) while this lasts.

## Period

Every 1 ms:

1. Read Q_BYTES of every TX queue. `sent` = bytes since the last sample × 8,000 / elapsed µs.
2. Read and clear Q_THROTTLED. Demand d = max(2a, m) if it was set, otherwise `sent` + floor(`sent` / 8). `a` is the queue's rate register.
3. Allocate over the queues in RUN.
4. Write the decreases, then the others, each as Q_RATE followed by Q_BURST.

`C` is read once, in step 1. Products use 64-bit arithmetic. d saturates at 2^32
− 1. A period with elapsed time 0 is skipped. After a CPU start or a queue start
a queue has no previous sample. Its demand is then max(2a, m) if throttled,
otherwise m. After a CPU start the first period only reads the counters and
clears Q_THROTTLED. START and RESUME both count as a queue start.

- **QOS-04** `sent` uses measured elapsed time. An early or late timer does not change its meaning.
- **QOS-05** Q_BURST is max(3,036, floor(Q_RATE / 8)) bytes: two full frames, or 1 ms at the assigned rate.

## Allocation

Inputs: `C`, `f` and s, x, w, d for the `n` queues in RUN.

- Limit: e = min(x, max(f, d)). Guarantee: g = min(e, s).
- Start with a = g and L = C − Σa. `A` is the set of queues with e > a.
- Repeat while `A` is not empty and L > 0:
  - W = Σw over `A`. share = floor(L · w / W), all from the same L.
  - If some queues in `A` need at most their share (e − a ≤ share), give each its need, subtract it from L, and remove them from `A`.
  - Otherwise give every queue in `A` its share. Then give 1 kbit/s each in ascending queue order until L is 0. Stop.

| ID | Property |
| --- | --- |
| QOS-10 | Σa = min(C, Σe) |
| QOS-11 | g ≤ a ≤ e |
| QOS-12 | The loop ends after at most `n` rounds |
| QOS-13 | After step 4 of each period that writes rates, Σ Q_RATE of the allocated queues ≤ C |
| QOS-14 | If that sum is ≤ C before step 4, it is ≤ C after each single register write |

QOS-10 needs Σg ≤ C, which QOS-01 and QOS-03 provide. Between a queue start and
the next period the sum may exceed C by at most P·f, because of QRC-04.

## Worked examples

`C` = 10,000,000, `f` = 9,765. Policy: queue 0 has m = 2,000,000. Queue 3 has x
= 1,000,000. Weights are 1, 1, 2, 1.

| Demand | Allocation |
| --- | --- |
| All queues want `C` | 3,745,118 · 1,754,882 · 3,500,000 · 1,000,000 |
| Queue 0 idle, others want `C` | 9,765 · 3,000,000 · 5,990,235 · 1,000,000 |

Both rows sum to exactly 10,000,000. Remainder rule: four equal queues with a
capacity of 10,243, used only in unit tests, get 2,561 · 2,561 · 2,561 · 2,560.

Rate drop: m = 9,970,705 for queue 0 is legal at `C` = 10,000,000. At `C` =
1,000,000, `f` is 976 and the reserves become 997,072 · 976 · 976 · 976, which
sum to 1,000,000.

## Loop targets

Acceptance targets for the implemented loop in the primary profile, measured in
virtual time with frames of 1,518 bytes at even spacing and a DMA latency of 1
to 4 µs. With 8 chains in flight, a longer latency limits a queue below the link
rate. The targets are not results.

A queue is *saturated* if its ring always holds work. The *ideal allocation* is
the allocation for d = 3C for saturated queues and d = 1.125 × offered load for
the others. *Offered load* is the mean over the measured window. A frame that
finds no free descriptor is dropped by the source and still counts. A queue
should send the smaller of its ideal allocation and its load.

| ID | Workload | Target |
| --- | --- | --- |
| QOS-20 | Queue 0 returns from idle to saturation while the others are saturated | Q_RATE reaches m within 2 periods |
| QOS-21 | Each load varies per ms by at most ±5% around a fixed mean | From period 20 on, each queue's average over any 10 periods is within 5% of `C` of what it should send |
| QOS-22 | Same, with at least one saturated queue without `max` | From period 20 on, link use over any 10 periods is at least 87% |

The margin of 1/8 in the demand estimate is why QOS-22 is not higher: up to one
ninth of the link can be reserved and unused. Loads that vary by ±20% per ms, or
arrive in bursts, have no target. A small bursty queue with a large guarantee
can hold most of the link for a few periods. The report states the measured
error.
