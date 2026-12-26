# Computing time

The longest measured pass of each handler, against the [limits of a
pass](spec/firmware.md#computing-time). The job `rv32` writes this page and compares it.
A change of the firmware [copies the new one](automation.md#computing-time).

- The numbers are measurements of the image that the pinned compiler builds from this tree.
- The reference CPU is an assumption. It needs 0.01 µs for an instruction and 0.1 µs more for a device access.
- The longest *measured* pass is not a proven worst case.

| Work | Instructions | Accesses | Cost µs | Limit µs | Margin µs | Input |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| FATAL | 215 | 9 | 3.05 | 100.00 | 96.95 | ERR_STICKY 0x1 |
| HOST | 246 | 8 | 3.26 | 100.00 | 96.74 | HOST_STATE 0x1 |
| QUEUE | 438 | 23 | 6.68 | 100.00 | 93.32 | 9 queues |
| CTRL | 11,309 | 143 | 127.39 | 100.00 | −27.39 | RSS_CONFIG, 309 bytes, status 0 |
| TABLE | 6,087 | 116 | 72.47 | 100.00 | 27.53 | MAC_TABLE_SET, 298 bytes, status 0 |
| TIMER | 646 | 35 | 9.96 | 100.00 | 90.04 | sweep |
| MBOX | 189 | 5 | 2.39 | 100.00 | 97.61 | MB_STATE 0x0 |
| LINK | 260 | 10 | 3.60 | 100.00 | 96.40 | link down |
| Idle pass | 63 | 3 | 0.93 | 100.00 | 99.07 |  |
| Pass after a failed hardware check | 37 | 1 | 0.47 | 100.00 | 99.53 |  |
| Start sequence | 2,694 | 16 | 28.54 | 10,000.00 | 9,971.46 | hardware accepted |
