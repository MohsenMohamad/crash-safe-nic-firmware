# Stage 3: answers of the second reading

These are the answers to the 27 cases of `docs/handoff/stage-3-second-reading.md`. They come
from the sections of virtio 1.3 that the file allows and from the facts in the file. Nothing
else of the repository was read. A status note about the order of work on this stage was
shown to the reader before the reading began. It named no case and no answer.

Sections read: 2.1, 2.4, 2.6, 2.7, 4.1.4.3 and 5.1, each with its subsections.

## Rules that many cases use

The tables refer to these by number.

| # | Rule | Basis |
| --- | --- | --- |
| R1 | After the reset is reported complete, nothing of the old life may reach the host: no byte, no used entry, no notification, also no notification about the link | 2.4.1: "MUST NOT send notifications or interact with the queues after indicating completion of the reset by reinitializing device status to 0, until the driver re-initializes the device" |
| R2 | Between the request and the report, chains may still be finished and reported. 2.1.2 forbids to consume buffers and to notify "before DRIVER_OK", and the request clears that bit in the card. Read strictly, everything after the request would be forbidden, which no card can keep. I read it as the time before the driver sets the bit | 2.4.1 puts the limit at the completion. 4.1.4.3.1: "present a 0 in device_status once that is done". The reading is *my choice* |
| R3 | After a queue stop is reported complete, the same holds for this queue. Up to then it may finish chains | 2.6.1.1.1: "MUST NOT execute any requests from that virtqueue, or notify the driver for it". 4.1.4.3.1: "MUST continue to present 1 in queue_reset as long as the queue reset is ongoing" |
| R4 | A driver can live with a chain that a reset or a queue stop leaves without a used entry. It takes all buffers back when the reset is over | 2.6.1.1.2: "After the queue has been successfully reset, the driver MAY release any resource associated with that virtqueue". 2.4.2 for the device |
| R5 | Used length: receive 12 + length of the frame (20 + length with a hash report), transmit 0, control 1 (9 for a command that reads coalescing values) | 2.7.8: "len the total of bytes written into the buffer". 5.1.6 and 5.1.6.5 for the sizes |
| R6 | ABORT starts no new write of a used element or used index. One that is already under way cannot be called back and may still become visible until the queue is HALTED | *Facts above* for the first sentence. The second is *my choice*, because "writes no used index any more" can also be read as a promise that nothing becomes visible |
| R7 | Coalescing off and `avail.flags` 0: one notification for each returned chain, right after its index is visible | 2.7.7.2: "If flags is 0, the device MUST send a notification". 5.1.6.5.9.1: "the notification conditions are met after every packet" |
| R8 | A device reset sets the settings back to their first values, before the reset is reported. That is one more commit | 5.1.6.5.2.1: "MUST have an empty MAC filtering table on reset". 5.1.6.5.9.6: "Upon reset, a device MUST initialize all coalescing parameters to 0". 5.1.6.5.6.2: "After initialization of reset, the device MUST queue packets only on receiveq1" (the words there are "initialization of reset"). That it happens before the report is *my choice* |
| R9 | A refused command means that the state of the queue was newer than what the firmware had read. It is not a fault of the card. The firmware clears the error bit, reads the state again and acts on that | *Facts above*, and *my choice* for the reaction |
| R10 | A queue that the host has switched off must go through RELEASE and START, also if it is on again when the firmware looks. RESUME is wrong there | 2.6.1.1.1: "MUST reset any state of a virtqueue to the default state, including the available state and the used state" |
| R11 | START has to look at the available ring by itself. It must not wait for a doorbell | 2.7.10.1 obliges the driver to notify once after it has written the index. It owes no second one. How the card does it is *my choice* |
| R12 | A command that is still in the slot when its queue is reset must not be carried out or answered later. The slot has to be empty before the reset, or the queue stop, is over for the driver | 2.4.1 and 2.6.1.1.1. The facts name only the answer as a way to empty the slot, see "What is missing" |

*Ends the reset* in the tables means: every queue HALTED and then RELEASE, slot empty,
settings at their first values, then the one write that reports the reset.

An operation that never ends is given up after 20 ms with FORCE. In the cases where every
operation ends in time, HALTED comes at most 200 µs after ABORT for each operation under way.

## The cases

### C1: receive write under way, reset, write ends or ABORT

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Two results. Returned with 12 + frame length, if the used element and the index are also written before ABORT. Never returned, if ABORT comes in between | Never returned |
| Memory | The whole writable part of the buffer up to the end of the write. The used element and the index up to ABORT, or up to HALTED for one under way (R6) | The writable part of the buffer until HALTED, which is the end of the write. No used element, no index |
| Notification | 1 if the chain is returned, before the reset is reported. Otherwise 0 | 0 |
| Command | *does not apply* | As X first |
| Settings | The first values, after the reset. X and Y change nothing | As X first |
| Refused | No. ABORT is legal in RUN | No |
| Next | ABORT, then wait for HALTED over several passes, RELEASE, then *ends the reset* | Wait for HALTED (up to 200 µs), RELEASE, then *ends the reset*. FORCE only if the write never ends |
| Basis | *Facts above*. 2.4.1. 2.7.8.3: "MUST NOT make assumptions about data in device-writable buffers beyond the first len bytes" | *Facts above*. 2.4.1 |

A driver can live with both results of X first (R4). The buffer may hold the full frame and still
be without a used entry. The report of the reset must wait for HALTED of every queue, otherwise
the write could land in memory that the driver has already given away, which breaks 2.4.1.

### C2: transmit read under way, reset, read ends or ABORT

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Two results. Returned with length 0, or never returned if ABORT comes before the index. The up to 7 other chains fetched in advance are also each returned or never returned | Never returned, also the others that were fetched in advance and have no index write under way |
| Memory | No byte of the buffer, it is only read. The used element and the index as in C1 | None. The card may read the buffer until HALTED |
| Notification | 1 for each returned chain, before the reset is reported | 0 |
| Command | *does not apply* | As X first |
| Settings | The first values, after the reset | As X first |
| Refused | No | No |
| Next | As C1 | As C1 |
| Basis | 2.6 on the used length: "the number of bytes it has written to memory". 2.7.5.1: "MUST NOT write to a device-readable buffer". 2.4.1 | *Facts above*. 2.4.1 |

Whether the frame of this chain still goes out on the cable is not decided by the facts or the
standard. Both are allowed, and the driver cannot tell. In both orders a frame may go out although
its chain has no used entry. My choice: a frame whose first bit has not left at ABORT is dropped, and
a frame that was read only in part is never sent.

### C3: transmit frame on the cable, reset, last bit or ABORT

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Returned with length 0 if the index was visible before ABORT, otherwise never returned. The facts tie the used entry to the end of the read, not to the last bit | As X first. The last bit has no influence on the chain |
| Memory | No byte of the buffer. The used element and the index at most until HALTED | As X first |
| Notification | 1 if returned, before the reset is reported. Otherwise 0 | As X first |
| Command | *does not apply* | As X first |
| Settings | The first values, after the reset | As X first |
| Refused | No | No |
| Next | HALTED, RELEASE, *ends the reset* | As X first. HALTED does not wait for the cable, because sending is no operation on the memory of the host |
| Basis | *Facts above* for the chain. 2.4.1 says nothing about the cable | *My choice* for the frame: it leaves complete and with a correct checksum, also if the reset is reported in the meantime |

With Y first two results are thinkable: the frame is finished, or it is cut. The standard allows both,
because it speaks only of notifications and queues. A driver can live with both. The other end of the cable
sees a broken frame if it is cut, so finishing is better. Missing in the facts: whether ABORT and FORCE
act on the cable, and whether the used entry waits for the last bit.

### C4: used element visible, index not, index or ABORT

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Returned with its normal length (R5) | Never returned, if the write of the index had not begun. Returned, if it was already under way and ends before HALTED (R6) |
| Memory | The used element is there. Nothing more after the index | The used element stays in memory without a meaning. The index can change until HALTED, if its write was under way |
| Notification | 1, before the reset is reported. If ABORT falls between the index and the notification, it may still be sent or be left out | 0 if the index does not become visible. If it does, 0 or 1, before the reset is reported |
| Command | *does not apply* | As X first |
| Settings | The first values, after the reset | As X first |
| Refused | No | No |
| Next | ABORT, HALTED, RELEASE, *ends the reset* | HALTED, RELEASE, *ends the reset* |
| Basis | 2.7.8.2: "MUST set len prior to updating the used idx". 2.7.7.2 | *Facts above* and *my choice* (R6) |

A driver can live with every result. It reads used elements only up to the index, so an element without
an index does not exist for it. A returned chain without a notification would break the words of 2.7.7.2
("MUST send a notification") in normal operation. With a reset requested it does no harm, because the driver
waits for the end of the reset and not for a notification.

### C5: receive write did not end, ABORTING for 20 ms, write ends or FORCE

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Never returned in this life of the queue. ABORTING writes no used element | As X first |
| Memory | The writable part of the buffer until the write ends. After that nothing, the queue is HALTED by itself | The writable part of the buffer until FORCE. Any part of it may have changed. After FORCE nothing, also when the write ends later |
| Notification | 0 for this chain | 0 for this chain |
| Command | *does not apply* | As X first |
| Settings | Unchanged. The first values if the reason was a reset | As X first |
| Refused | Yes, FORCE is refused: the queue is HALTED and no longer ABORTING. R9: clear the error bit, read the state, go on from HALTED | No |
| Next | RELEASE if a reset or a queue stop is the reason. RESUME if the firmware recovers the queue and the host asked for nothing | As X first, from HALTED |
| Basis | *Facts above*: "HALTED when no operation is under way" | *Facts above*: "cut off from the memory" |

The case does not say why the queue was aborted, so *Next* has two branches. Whether the chain is fetched
again after a RESUME is the question of C11. The firmware must not take the refused FORCE for a fault and must
not give it again. With 20 ms for the operation both promises hold: 20 of 40 ms for a reset, and 20 ms in
STOPPING plus 20 ms in ABORTING of 60 ms for a queue stop.

### C6: old write ends after FORCE, reset and new start

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Old chain: never returned. New chain: fetched when the next frame arrives, returned with 12 + length of that frame | As X first. The old end arrives while the new chain is in flight and must not count as the end of the new write |
| Memory | Nothing changes by the old write. The buffer changes only by the write of the new chain | As X first. Only the bytes of the new frame, up to the new index |
| Notification | 0 for the old chain. 1 for the new chain, after its index | As X first |
| Command | *does not apply* | As X first |
| Settings | The first values, and what the driver has set since the reset | As X first |
| Refused | No | No |
| Next | None. The queue is in RUN | None |
| Basis | 2.4.1, R1. *Facts above*: "cut off from the memory" | 2.7.8.2: "MUST write at least len bytes to descriptor, beginning at the first device-writable buffer, prior to updating the used idx" |

The same descriptor and the same address are in use twice, so the card must tell the two writes apart by the
life of the queue and not by the address or the descriptor. If the old bytes reached the buffer, 2.4.1 would be
broken. If the old end were taken for the new one, the new index could become visible before the new bytes, which
breaks 2.7.8.2. The late end must also not count as "under way" for a later ABORT of the new life.

### C7: transmit queue switched off, new chain or STOP, switched on again after 1 ms

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Two results. If it is fetched before STOP: sent and returned with length 0 in the old life. If not: it stays in the available ring. When the base index of the new start still has it ahead, START must fetch it without another doorbell, and it is returned with length 0 in the new life | Not fetched in the old life. In the new life as in X first, second result: fetched after START, without a new doorbell |
| Memory | The used element and the index of the old life until HALTED. In the new life those of the new ring | No change by this chain before START |
| Notification | 1 for each returned chain. In the old life before HALTED, in the new life after the index | 1 after the index in the new life, if the chain is there |
| Command | *does not apply* | As X first |
| Settings | Unchanged. The coalescing values of this one queue go back to those of the command for all transmit queues | As X first |
| Refused | No | No. The doorbell of a queue that is STOPPING, HALTED or DISABLED must not be an error |
| Next | Wait for HALTED, RELEASE, START. Not RESUME (R10) | As X first |
| Basis | R3, R10, R11. 5.1.6.5.9.6: "Upon disabling and re-enabling a transmit virtqueue, the device MUST set the coalescing parameters" | R10, R11. 2.7.10.2: "MUST handle spurious notifications from the driver" |

This is the case where a chain can be forgotten. The driver has notified once, as 2.7.10.1 asks, and does nothing
more. If the card drops that doorbell and START waits for the next one, the chain waits forever. A driver cannot live
with that. If the driver has set up a new ring with an index of 0, as 2.6.1.2 describes, the old chain is gone and
nothing is to be fetched. A driver can live with that, because it did it itself. It also follows from
4.1.4.3.2 that the queue was HALTED before it was switched on again, because the driver must read back the end of the
queue reset first.

### C8: queue off and STOPPING, on again or HALTED

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Returned with its normal length (R5), written to the old ring. STOPPING finishes what it has fetched | As X first |
| Memory | The buffer, the used element and the index until HALTED | As X first. HALTED comes before the queue is on again, so nothing of the old life changes in the new one |
| Notification | 1, before HALTED | As X first |
| Command | *does not apply* | As X first |
| Settings | Unchanged. The coalescing values of this queue go back as in C7 | As X first |
| Refused | No. RESUME would be accepted, and it would be wrong | No. The same danger with RESUME |
| Next | STOP cannot be taken back. Wait for HALTED, RELEASE, START | RELEASE, START |
| Basis | R10. 4.1.4.3.2: "the driver MUST NOT consider queue reset to be complete until it reads back 0 in queue_reset" | R3, R10 |

With X first the driver breaks 4.1.4.3.2, because it switches the queue on before the stop is complete. If it has already
set up the ring anew, the last used entry of the old life lands in the new ring. That is the fault of the driver. The card
stays correct with RELEASE and START in both orders. The firmware sees the same in both orders: HALTED and enabled. The
same picture appears after its own recovery (C11), where RESUME is right. The state alone does not tell the two apart,
see "What is missing".

### C9: coalescing (4, 100), one chain not reported, queue off, time 100 or STOP

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Both returned with their normal length. The second one at 150, while the queue is STOPPING | As X first |
| Memory | The buffer of the second chain, its used element and the index until 150 | As X first |
| Notification | The first chain: 1 at 100. The second chain: its own 100 µs would end at 250, but the queue is HALTED at about 150. So either one more before HALTED, or none | The first chain at 100 at the latest. The time goes on in STOPPING. The second as in X first. So 1 or 2, none after HALTED |
| Command | *does not apply* | As X first |
| Settings | Unchanged | Unchanged |
| Refused | No | No |
| Next | STOP, HALTED, RELEASE. Then DISABLED until the host switches it on | HALTED, RELEASE |
| Basis | 5.1.6.5.9.1: "when max_usecs microseconds elapse, or upon sending/receiving max_packets packets, whichever happens first". R3 | R3. 5.1.6.5.9.6: "best-effort: the device MAY generate notifications more or less frequently than specified" |

For the second chain two results are allowed: a notification just before HALTED, or none. A driver can live with both,
because it looks through the ring itself after the stop. I recommend to send what is open before HALTED, because then no
used chain is ever left without a notice, and the same rule helps in C11. A notification at 250 would break 2.6.1.1.1.

### C10: as C9, but with a reset: time 100 or ABORT

| Point | X first | Y first |
| --- | --- | --- |
| Chain | First chain: returned at 0. Second chain: never returned, if ABORT comes before its index at 150 | As X first |
| Memory | The buffer of the second chain until 150, or until HALTED. No used entry for it | As X first |
| Notification | 1 at 100, for the first chain. 0 for the second | 0 or 1 for the first chain. If 1, at 100 and before the reset is reported. 0 for the second |
| Command | *does not apply* | As X first |
| Settings | The first values, after the reset. Coalescing is then off | As X first |
| Refused | No | No |
| Next | ABORT, HALTED, RELEASE, *ends the reset* | HALTED, RELEASE, *ends the reset* |
| Basis | 5.1.6.5.9.1. R2 | R1, R2. The facts do not say what ABORT does with the open notification |

With Y first both results are allowed until the reset is reported, and a driver can live with both. I prefer none after ABORT,
because the driver no longer waits for one. The time must be stopped at RELEASE at the latest. If the reset is
complete at 50 µs after a short operation and the time still ran out at 100, 2.4.1 would be broken.

### C11: coalescing (8, 1,000,000), recovery without a wish of the host, HALTED or flags 1

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Three chains: returned before. The fourth: two results, *fetched again* after RESUME or *never returned*. See below | As X first |
| Memory | The buffer of the fourth chain until FORCE. After RESUME again, if the chain is fetched again | As X first |
| Notification | Two results. 1 for the three chains, if the queue sends what is open at HALTED. 0, if it keeps the count and the time: at 1 s after the first of the three, `avail.flags` is 1 | 0, as long as `avail.flags` is 1. The three chains stay unreported, and that is what the driver asked for |
| Command | *does not apply* | As X first |
| Settings | Unchanged. The recovery must not set the coalescing values back, because the host did not switch the queue off | As X first |
| Refused | No, unless the operation ends just before FORCE (C5) | As X first |
| Next | RESUME. No RELEASE, because the base index of the host is old. The host must not be told of a queue stop that it did not ask for | As X first |
| Basis | 5.1.6.5.9.1. 2.7.7.2: "If flags is 1, the device SHOULD NOT send a notification" | 2.7.7.2. 2.7.14: re-checking for more used buffers "after notifications are re-enabled" |

**Notification.** If the driver never sets the flag, the three chains must be reported at the latest 1,000,000 µs after the
first one, also across HALTED and RESUME. A recovery that forgets the count and the time breaks 5.1.6.5.9.1, and the driver
would wait for the next chain without a limit. To send at HALTED or to keep the time are both allowed.

**Fourth chain.** "The queue runs on from its own indices" does not say whether the available index of the queue stands before or
behind a chain that was fetched and aborted. The standard sets no time limit for a used entry, so never returning is not
against its words. A driver can live only with *fetched again*: without it the descriptors are lost until the next queue
reset. A frame that had been sent before the abort can then go out twice, which a network tolerates. Chains fetched in advance
that were aborted need the same treatment. One exception: if the operation that did not end is the write of the used
index, the driver may already see the chain as returned. Then a new fetch could write into a buffer that the driver has
already taken back. In that case the card has to repeat the index and not the chain.

### C12: command in the slot, reset, commit and answer or ABORT

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Two results. Returned with length 1, if the byte, the used element and the index are written before ABORT. Otherwise never returned | Never returned |
| Memory | The status byte until its write ends, at most until HALTED. The used element and the index as in C1 | None. The write of the byte was never started |
| Notification | 1 if returned, before the reset is reported. Otherwise 0 | 0 |
| Command | OK (or ERR for a command that is not valid), if the chain is returned. Otherwise the driver gets no status. The settings change once by the command and once by the reset (R8) | No status. The settings change once, by the reset. The firmware must not commit the command any more |
| Settings | The first values. The command leaves nothing behind | As X first |
| Refused | No | No for ABORT. If the firmware answers afterwards anyway, the facts do not say whether that is refused |
| Next | ABORT, HALTED, RELEASE, *ends the reset* | HALTED, RELEASE, empty the slot (R12), *ends the reset* |
| Basis | R1, R8. 5.1.6.5.2.1: "MUST update the MAC filtering table before it consumes" the command | R1, R12 |

A driver can live with all results. After the reset the first values hold, whether the command was carried out or not. When
the firmware sees the reset and the command in the same pass, it may still carry out the command. My choice is to drop it, because
nobody needs the answer and the 40 ms are running. If the old command stayed in the slot and were carried out after the new
start, a setting would change that the new driver never asked for. That breaks 5.1.6.5.2.1, and its answer would break 2.4.1.

### C13: command committed and not answered, reset, answer or ABORT

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Two results, as C12 X first | Never returned |
| Memory | The status byte until its write ends, at most until HALTED. The used element and the index as in C1 | None |
| Notification | 1 if returned, before the reset is reported. Otherwise 0 | 0 |
| Command | OK if the chain is returned, otherwise no status. The settings change once by the command (already done) and once by the reset | No status, although the command was carried out. The settings change as in X first |
| Settings | The first values | As X first |
| Refused | No | No for ABORT. An answer after it: as in C12 |
| Next | ABORT, HALTED, RELEASE, *ends the reset* | HALTED, RELEASE, empty the slot (R12), *ends the reset* |
| Basis | R1, R8 | R1, R8, R12 |

A driver can live with both. The danger is not the missing status but the commit that has already happened. The reset must take it
back before it is reported. Firmware that restarted in between does not know of the commit, so the reset has to set the first
values always and not only when it remembers a change.

### C14: write of the status byte under way, reset, byte written or ABORT

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Two results. Returned with length 1, or never returned if ABORT comes before the index | Never returned |
| Memory | The status byte has changed. The used element and the index as in C1 | The status byte until HALTED, at most 200 µs after ABORT. Not the used element, not the index |
| Notification | 1 if returned, before the reset is reported. Otherwise 0 | 0 |
| Command | OK if returned. Otherwise the byte OK is in memory, but the driver may not look at it. The settings change as in C13 | No status, although the byte OK may be in memory. The settings change as in C13 |
| Settings | The first values | As X first |
| Refused | No | No |
| Next | ABORT, HALTED, RELEASE, *ends the reset*. The slot is already empty | HALTED, RELEASE, *ends the reset*. FORCE after 20 ms if the write never ends |
| Basis | 2.7.8.2. R1 | 2.7.8.3: no assumptions about data "beyond the first len bytes". R1 |

A driver can live with all results. A byte in memory without an index is not an answer. The report of the reset must not come
before HALTED, otherwise the byte could land in memory that belongs to somebody else by then.

### C15: control queue aborted with a command in the slot, RESUME or off and on again

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Two results. Returned with length 1, if the slot has survived ABORT and the firmware answers, or if the chain is fetched again. Never returned, if ABORT has dropped the slot and the index stands behind the chain | Never returned. The new life starts at the base index of the host and does not know the old chain |
| Memory | The status byte, the used element and the index until the queue is HALTED again | None by the old command. The driver may have given its buffer away when the stop was reported |
| Notification | 1 if returned, after the index | 0 for the old command |
| Command | OK or ERR, if returned. The settings change once, or twice with the same values if the command had been committed before the abort | No status for the old command. The settings change 0 times by it, or once if it had been committed before the switch |
| Settings | The set with the command. If the chain is never returned and was not committed: the old set | The old set, or the set with the command if it was already committed. A queue reset does not take settings back |
| Refused | No. RESUME is legal in HALTED with the queue enabled | By the facts it is *not* refused, because the queue is enabled again. That is wrong. It would have to be refused |
| Next | After RESUME: carry out the command, answer it. For the switch that follows: STOP, answer an open command so that the queue can become HALTED, RELEASE, START | RELEASE, empty the slot (R12), START. No RESUME |
| Basis | *Facts above*. 5.1.6.5: "the device sets the ack byte" | 2.6.1.1.1: "MUST NOT execute any requests from that virtqueue" and "MUST reset any state of a virtqueue". R10 |

**X first.** The driver can live only with the first result. It still waits, and the standard gives it no other way out than a reset.
To carry out the same command twice is harmless, because the commands set values and do not add to them. The same holds for
adding a VLAN or a MAC address that is already there, as long as the second run also answers OK. The facts do not say to which chain the operation belonged that did not
end. If it was the command before this one, its own chain is the question of C11.

**Y first.** The queue is already HALTED, so the host is told at once that the stop is complete, and it can switch the queue on again
between two register accesses of the firmware. The firmware has read "HALTED, enabled" before and reads the same afterwards.
If it then gives RESUME, the hardware uses the old indices on a new ring. This breaks 2.6.1.1.1, and it can write a status byte
into memory that the driver has released. With the facts as they are the firmware cannot avoid this. The hardware has to remember
that the queue was switched off and refuse RESUME until RELEASE.

### C16: command in the slot, answer or restart of the CPU

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Returned with length 1. The hardware does it alone after the answer | Returned with length 1, later by the time of the restart |
| Memory | The status byte, the used element, the index, until the index is visible | As X first |
| Notification | 1, after the index | As X first |
| Command | One status, OK or ERR. The settings change once. After the restart the slot is empty, or it holds the next command | One status. The settings change once. If the commit had already happened before the restart, it is done again with the same values, so nothing new is active |
| Settings | The set with the command (the old set for ERR) | As X first |
| Refused | No | No |
| Next | None. The firmware must not answer again after the restart, the empty slot tells it so | Read the slot, carry out the command from the beginning, commit, answer |
| Basis | *Facts above*: "The answer empties the slot" | *Facts above*: the slot goes on without a change |

The driver sees no difference except the time. One condition: the second run must come to the same status as the first. A command that
adds an entry to a table that is now full must answer OK if the entry is already there, and not ERR.
One command is not neutral when it is repeated: the one that confirms an announcement (5.1.6.5.4). A second run could clear a request that is newer than
the command.

### C17: half of the new settings written, commit or restart of the CPU

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Returned with length 1, after the restart | As X first |
| Memory | The status byte, the used element, the index | As X first |
| Notification | 1, after the index | As X first |
| Command | One status, OK. The settings change once by X. After the restart the command is still in the slot and is committed again with the same values | One status, OK. The settings change once, after the restart |
| Settings | The new set | The old set until the commit after the restart, then the new one. Never a mixture |
| Refused | No | No |
| Next | Carry out the command again, answer it | Begin again from the *active* set, not from the half that was written. Commit, answer |
| Basis | *Facts above*: the settings change in one step (*commit*) | *Facts above*: "A change of settings that is not committed is lost" |

I read X first as: the second half is written, then the commit, then the restart. The driver sees no difference between the two
orders. A received frame sees either the old or the new set as a whole.

### C18: command committed and not answered, restart or next received frame

| Point | X first | Y first |
| --- | --- | --- |
| Chain | The command: returned with length 1 after the restart. The frame: returned with 12 + length in the queue that the *new* set names, or dropped if the new filters say so | As X first |
| Memory | The buffer of the frame. The status byte. The used entries of both | As X first |
| Notification | 1 for the frame, 1 for the command | As X first |
| Command | One status, OK. The settings change once. A second commit after the restart brings the same values | As X first |
| Settings | The new set, without a gap | As X first |
| Refused | No | No |
| Next | Carry out the command again or see that it is active, answer it | As X first |
| Basis | *Facts above*: "uses the set that is active when its classification starts", and the active settings go on during a restart | As X first |

The order has no influence. The frame uses the new set although the driver has not seen OK yet. The standard allows that: the
settings must be in place before the command is returned (5.1.6.5.2.1), and nothing says that they must not be active
earlier. Firmware that commits first values when it starts would break this case: a frame would for a moment use a set that nobody
asked for. So after a restart it must first find out whether a reset is requested.

### C19: queue STOPPING, reset requested, HALTED or ABORT

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Returned with the normal length. STOPPING had finished everything | Never returned for what is still in flight. One whose index write is under way: R6 |
| Memory | Nothing after HALTED | The buffers in flight until HALTED. No new used entry |
| Notification | 1 for each returned chain, before HALTED | None for the chains that are cut off. Those returned before ABORT: before the reset is reported |
| Command | *does not apply* | As X first |
| Settings | The first values, after the reset | As X first |
| Refused | Yes, ABORT is refused, because the queue is HALTED. R9 | No. ABORT is legal in STOPPING |
| Next | Clear the error bit, RELEASE, *ends the reset* | Wait for HALTED, FORCE after 20 ms if needed, RELEASE, *ends the reset* |
| Basis | *Facts above*. R3 | *Facts above*. R1, R4 |

In both orders the host is told that the queue stop is complete when the queue is HALTED, and later that the reset is complete.
A driver can live with both. When the reset is requested while a queue is STOPPING, the firmware has to give ABORT at once. If it first
waited the 20 ms of the stop and then the 20 ms of the abort, the 40 ms of the reset would be used up.

### C20: queue about to be started, START or reset

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Chains that the queue fetches between START and ABORT are returned or never returned, as in C1 and C2. Chains not fetched stay in the ring and are never returned | Not fetched, never returned |
| Memory | Buffers and used entries of the fetched chains until HALTED | None |
| Notification | 1 for each returned chain, before the reset is reported | 0 |
| Command | *does not apply* | As X first |
| Settings | The first values, after the reset | As X first |
| Refused | No | Yes, START is refused, because the request has cleared DRIVER_OK. R9 |
| Next | ABORT, HALTED, RELEASE, *ends the reset* | Clear the error bit. The queue is DISABLED and needs no command. *Ends the reset* |
| Basis | R1, R2 | *Facts above*. 2.1.2: "MUST NOT consume buffers or send any used buffer notifications to the driver before DRIVER_OK" |

A driver can live with both. DRIVER_OK cannot come back between the two reads and START, because only the firmware can report the
end of the reset. So the check in the hardware is sufficient here.

### C21: queue about to be started, START or switched off

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Chains fetched before STOP are finished and returned. Others are never returned in this life | Not fetched, never returned in this life |
| Memory | Buffers and used entries of the fetched chains until HALTED | None |
| Notification | 1 for each returned chain, before HALTED | 0 |
| Command | *does not apply* | As X first |
| Settings | Unchanged | Unchanged |
| Refused | No | Yes, START is refused, because the queue is not enabled. R9 |
| Next | STOP, HALTED, RELEASE | Clear the error bit. The queue is DISABLED, no command is needed |
| Basis | R3 | *Facts above*. 4.1.4.3.1: "MUST present 0 in both queue_reset and queue_enable when queue reset has completed" |

With Y first the facts leave a gap. The host is told of the end of a stop "as soon as the queue is HALTED", but a DISABLED queue
never becomes HALTED. A driver that follows 4.1.4.3.2 waits until the stop is reported. It must be reported at once for a queue that is
DISABLED, otherwise the driver waits forever. If the host then switches the queue on again before START arrives, START is accepted, and that
is right, because it takes the base index that is valid now.

### C22: link changes again, change or clearing of the event bit

| Point | X first | Y first |
| --- | --- | --- |
| Chain | *does not apply* | As X first |
| Memory | *does not apply* | As X first |
| Notification | Change of the configuration, not a used buffer: one that covers the new state. The firmware reads the new state in this pass | One in this pass, because the read comes last and already sees the new state. The event bit is set again, so a further pass follows. It finds nothing new and sends none, or one that is not needed |
| Command | *does not apply* | As X first |
| Settings | Unchanged. The link bit in the status field shows the last state | As X first |
| Refused | No | No |
| Next | None. The event bit is clear | One more pass that clears the bit and reads the state again |
| Basis | *Facts above* (setup of the case). 5.1.4: the link is in the status field | As X first. 2.7.7.1 on spurious notifications speaks of the queues, so that the driver tolerates an extra one here is *my choice* |

A driver can live with both. The state that it reads at the end is the last one. If the link goes down and up again before the read, the driver
may never see the short change. That is allowed, because the field shows a state and does not count events. The order "read first,
clear afterwards" would lose a change. One more danger outside of X and Y: if the CPU restarts after the bit is cleared and before the new state is
published, the event is lost. So the firmware has to compare the state of the link once after every start, without the bit.

### C23: queue pairs from 4 to 2, frame for pair 3 under way, chain returned or OK seen

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Returned with 12 + frame length, in pair 3 | If the answer was given too early: returned with 12 + frame length in pair 3, *after* the driver has seen OK. This breaks the standard |
| Memory | The buffer in pair 3, its used element and the index, until the write ends. Nothing in pair 3 after OK | The same bytes, but still after OK |
| Notification | 1 for the frame, before the one for the command | 1 for the frame, after OK |
| Command | One OK. The settings change once, at the commit | As X first |
| Settings | The new set with 2 pairs | As X first |
| Refused | No | No |
| Next | None. The queues of the pairs 3 and 4 stay in RUN until the host switches them off | Nothing can repair it any more. The firmware must not let it come to this order |
| Basis | 5.1.6.5.6.2: "MUST NOT queue packets on receive queues greater than virtqueue_pairs once it has placed the VIRTIO_NET_CTRL_MQ_VQ_PAIRS_SET command in a used buffer" | The same sentence, broken |

Only X first is correct. The commit alone is not enough, because the frame was classified with the old set. The firmware has to commit, and then
answer only when all frames of the old set are written and returned. It never waits inside a pass, so it looks again in each pass. If the write never ends, it
recovers the queue as in C11 and answers after FORCE. After a restart in between, the command is still in the slot. It is committed again, and the
wait starts again. Missing in the facts: how the firmware sees that no frame of the old set is under way. The state of the queue does not show it, because
the queue stays in RUN. Many drivers would survive the late chain, because the queue of pair 3 is still set up and its buffers are still offered. The words of the standard forbid it anyway.

### C24: received frame in classification, end of it or STOP

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Two results. If a chain is fetched before STOP: returned with 12 + frame length. If STOP comes between the end of the classification and the fetch: no chain, as in Y first | No chain is fetched. STOPPING fetches nothing more. The next chain of the ring stays there and is never returned in this life |
| Memory | The buffer, the used element and the index until HALTED, if a chain was fetched. Otherwise none | None |
| Notification | 1 if a chain is returned, before HALTED. Otherwise 0 | 0. If the frame goes to another queue, 1 there |
| Command | *does not apply* | As X first |
| Settings | Unchanged | Unchanged |
| Refused | No | No |
| Next | STOP, HALTED, RELEASE | HALTED, RELEASE |
| Basis | *Facts above*. R3 | 5.1.6.5.6.2 (automatic steering): "the device SHOULD re-select another random queue. If all receive queues are being reset, the device MUST drop the packet". 5.1.6.5.7.3 (RSS): "the device MUST drop the packet" |

With Y first the result depends on the steering. With RSS the frame is dropped. With automatic steering it should go to another queue, and dropping it
is a deviation from a SHOULD. A driver can live with both. The frame must not wait for the queue, and it must not hold up the frames behind it.
The queue is "being reset" as soon as the host switches it off, not first at STOP. With RSS, a frame that is steered to the queue between these two
moments and is returned (X first) breaks the words of 5.1.6.5.7.3. A driver can live with it, because the stop is not complete
yet. If the stop is only a recovery by the firmware, the standard has no rule, and I would drop the frame as well (*my choice*).

### C25: transmit queue DISABLED with a chain in the ring, doorbell or START

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Fetched after START, returned with length 0. The doorbell came before, so START has to look at the ring itself (R11) | Fetched once and returned with length 0. Either directly at START, or at the doorbell |
| Memory | The used element and the index. No byte of the buffer | As X first |
| Notification | 1, after the index | As X first |
| Command | *does not apply* | As X first |
| Settings | Unchanged | Unchanged |
| Refused | No | No |
| Next | START | None. The queue is in RUN |
| Basis | 2.7.10.1: "If flags is 0, the driver MUST send a notification". It has done so. R11 | 2.7.13.3: "The device MAY access the descriptor chains the driver created and the memory they refer to immediately". 2.7.10.2: "MUST handle spurious notifications from the driver" |

In both orders the chain is sent exactly once. With X first a chain that waits for a second doorbell would wait forever, and a driver cannot live with
that. With Y first the doorbell may be one too many, and it must not lead to a second fetch.

### C26: reset complete, DRIVER_OK not set, doorbell or link down

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Not fetched, as long as DRIVER_OK is not set. After DRIVER_OK and START it is fetched without a new doorbell (R11), if the ring is still the valid one | As X first |
| Memory | None | None |
| Notification | 0, neither for the queue nor for the link | 0 |
| Command | *does not apply* | As X first |
| Settings | The first values. The link bit in the status field shows "down" | As X first |
| Refused | No command is given. A START would be refused | As X first |
| Next | None until the host switches on the queue and sets DRIVER_OK. Then START | As X first |
| Basis | R1. 2.1.2: "MUST NOT consume buffers or send any used buffer notifications to the driver before DRIVER_OK" | R1. 2.4.1 speaks of "notifications" without a limit, so the one for the configuration is included |

The two events have no influence on each other. A doorbell in this state is no error of the card and has no effect. The firmware takes over the link state
without a notification. If the driver has read the link before the change and sets DRIVER_OK afterwards, it would not learn of the change.
So the card should send one change of the configuration after DRIVER_OK when the link has changed since the reset. This is *my choice*, the
sections that I may read do not ask for it. They also do not say whether the driver may ring before DRIVER_OK.

### C27: chain used, coalescing off, flags 1 or read of flags

| Point | X first | Y first |
| --- | --- | --- |
| Chain | Returned with 12 + frame length | As X first |
| Memory | Nothing more after the index | As X first |
| Notification | 0. The hardware reads 1 | 1, right after the read. The driver gets it although it has just asked for none |
| Command | *does not apply* | As X first |
| Settings | Unchanged | Unchanged |
| Refused | No | No |
| Next | None | None |
| Basis | 2.7.7.2: "If flags is 1, the device SHOULD NOT send a notification" | 2.7.7.2: "If flags is 0, the device MUST send a notification". 2.7.7: the methods are not "reliable, as they are not synchronized with the device" |

A driver can live with both. With X first it finds the chain, because it looks at the ring again after it has switched notifications on (2.7.14). This works only
if the hardware reads `avail.flags` *after* the index is visible, as the case says. If it read the flag earlier, it could see 1, the driver could set 0 and look
at the ring before the index is there, and nobody would report the chain. With X first a notification would also be legal, because 2.7.7.2 only says
SHOULD NOT, and 2.7.7.1 says that the driver "MUST handle spurious notifications from the device".

## What is missing

No case had to be left out. In these points the facts are not enough, so the answer above
rests on a choice or names two results.

| # | Missing | Cases |
| --- | --- | --- |
| M1 | How firmware that remembers nothing can tell "HALTED after an own recovery" (RESUME is right) from "HALTED, and the host has switched the queue off and on" (RELEASE and START are right). The hardware has to remember the switch and refuse RESUME | C8, C11, C15, also C7 |
| M2 | Where the available index of a queue stands after ABORT: before or behind the chains that were fetched and not returned | C5, C11, C15 |
| M3 | What ABORT, FORCE and RELEASE do with the slot, whether a waiting command counts as an operation under way, and whether an answer after ABORT is refused. I assume that it does not count and that ABORT leaves the slot as it is | C12, C13, C15 |
| M4 | Whether START looks at the available ring by itself, and what a doorbell does in a queue that is not in RUN | C7, C25, C26 |
| M5 | What STOP, ABORT and HALTED do with a notification that is still open, and with its time | C9, C10, C11 |
| M6 | How the host learns that a stop is complete when the queue was DISABLED | C21 |
| M7 | How the firmware sees that no frame of the old settings is under way | C23 |
| M8 | Whether ABORT has an effect on a frame that is on the cable or waits for it, and when a transmit chain is returned: after the read or after the last bit | C2, C3 |
| M9 | Whether a write of the used index that is already under way still becomes visible after ABORT | C1, C4, C19 |
| M10 | Which switch of the standard the card means by *enabled*: `queue_reset` and `queue_enable`, or something else. I took a queue reset as in 2.6.1. 4.1.4.3.2 forbids the driver to write 0 to `queue_enable` | C7, C8, C9, C15, C21 |
| M11 | Whether coalescing can be set for a single queue. If so, the value for all queues has to be kept as well, because a queue goes back to it when it is switched on again (5.1.6.5.9.6) | C7, C8 |

## Results that break the standard

| Case | Order | What breaks |
| --- | --- | --- |
| C15 | Y first, then RESUME | 2.6.1.1.1. By the facts the card accepts it, and the firmware cannot see the danger |
| C23 | Y first | 5.1.6.5.6.2. The answer must wait for the frames of the old settings |
| C24 | X first with RSS, if the frame is steered after the host has switched the queue off | 5.1.6.5.7.3. A driver can live with it |
| C8 | X first | 4.1.4.3.2, by the driver and not by the card |

These would break it if the card were built without care: a chain that waits for a second
doorbell (C7, C25), a late write after FORCE (C6), an old command that survives a reset
(C12, C13), and a notification after the end of a reset or a stop (C9, C10).
