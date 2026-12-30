# Computing time

The longest measured pass of each handler, against the [limits of a
pass](spec/firmware.md#computing-time). The job `rv32` writes this page and compares it.
A change of the firmware [copies the new one](automation.md#computing-time).

- The numbers are measurements of the image that the pinned compiler builds from this tree.
- The reference CPU is an assumption. It needs 0.01 µs for an instruction and 0.1 µs more for a device access.
- The longest *measured* pass is not a proven worst case.

| Work | Instructions | Accesses | Cost µs | Limit µs | Margin µs | Input |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| FATAL | 234 | 8 | 3.14 | 100.00 | 96.86 | ERR_STICKY 0x0 |
| HOST | 3,997 | 136 | 53.57 | 100.00 | 46.43 | HOST_STATE 0x1 |
| QUEUE | 3,994 | 134 | 53.34 | 100.00 | 46.66 | 9 queues |
| CTRL | 7,609 | 143 | 90.39 | 100.00 | 9.61 | RSS_CONFIG, 309 bytes, status 0 |
| TABLE | 4,831 | 116 | 59.91 | 100.00 | 40.09 | MAC_TABLE_SET, 298 bytes, status 0 |
| TIMER | 4,931 | 163 | 65.61 | 100.00 | 34.39 | sweep |
| MBOX | 193 | 5 | 2.43 | 100.00 | 97.57 | MB_STATE 0x0 |
| LINK | 263 | 10 | 3.63 | 100.00 | 96.37 | link up |
| Idle pass | 67 | 3 | 0.97 | 100.00 | 99.03 |  |
| Pass after a failed hardware check | 41 | 1 | 0.51 | 100.00 | 99.49 |  |
| Start sequence | 1,108 | 16 | 12.68 | 10,000.00 | 9,987.32 | hardware accepted |
