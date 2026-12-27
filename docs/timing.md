# Computing time

The longest measured pass of each handler, against the [limits of a
pass](spec/firmware.md#computing-time). The job `rv32` writes this page and compares it.
A change of the firmware [copies the new one](automation.md#computing-time).

- The numbers are measurements of the image that the pinned compiler builds from this tree.
- The reference CPU is an assumption. It needs 0.01 µs for an instruction and 0.1 µs more for a device access.
- The longest *measured* pass is not a proven worst case.

| Work | Instructions | Accesses | Cost µs | Limit µs | Margin µs | Input |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| FATAL | 230 | 8 | 3.10 | 100.00 | 96.90 | ERR_STICKY 0x0 |
| HOST | 1,020 | 46 | 14.80 | 100.00 | 85.20 | HOST_STATE 0x1 |
| QUEUE | 1,569 | 71 | 22.79 | 100.00 | 77.21 | 9 queues |
| CTRL | 7,605 | 143 | 90.35 | 100.00 | 9.65 | RSS_CONFIG, 309 bytes, status 0 |
| TABLE | 4,827 | 116 | 59.87 | 100.00 | 40.13 | MAC_TABLE_SET, 298 bytes, status 0 |
| TIMER | 790 | 35 | 11.40 | 100.00 | 88.60 | sweep |
| MBOX | 189 | 5 | 2.39 | 100.00 | 97.61 | MB_STATE 0x0 |
| LINK | 259 | 10 | 3.59 | 100.00 | 96.41 | link up |
| Idle pass | 63 | 3 | 0.93 | 100.00 | 99.07 |  |
| Pass after a failed hardware check | 37 | 1 | 0.47 | 100.00 | 99.53 |  |
| Start sequence | 902 | 16 | 10.62 | 10,000.00 | 9,989.38 | hardware accepted |
