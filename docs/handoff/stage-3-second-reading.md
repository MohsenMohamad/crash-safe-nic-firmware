# Stage 3: second reading of the races

Work out what a driver may see when two events of the network card overlap. Someone else
has worked out the same cases. The two answers are compared afterwards, so yours is of use
only if it is your own.

## What you may read

- [Virtio 1.3](https://docs.oasis-open.org/virtio/virtio/v1.3/virtio-v1.3.html): sections 2.1, 2.4, 2.6, 2.7, 4.1.4.3 and 5.1.
- This file, and nothing else of this repository. Not the specification, the plan, the tests, the code, a pull request or a report. They hold the other answer.

If you have seen one of them, say so and stop. If this file is not enough for a case, say
what is missing. That is a result, and not a reason to look it up.

## The card

A network card has receive queues, transmit queues and one control queue. All are virtio
split virtqueues in the memory of the host. *Hardware* moves the data. *Firmware* on a small
CPU decides when a queue starts and stops, and it carries out the control commands. It works
in *passes*: a pass reads some registers, writes some registers and ends. Between any two
register accesses anything else can happen.

| Fact | |
| --- | --- |
| Host switches | For each queue *enabled* or not. For the whole card DRIVER_OK, and a request for a device reset. Raising the request clears DRIVER_OK |
| Reset complete | The firmware reports it with one write. Only then does the host see that the reset is over |
| Queue stop complete | The host is told as soon as the queue is HALTED |
| Fetch | The hardware takes a chain from the available ring. It takes at most 8 in advance from a transmit queue, one from the control queue, and one for each received frame |
| DMA | After the fetch the hardware reads or writes the bytes of the chain, then writes the used element and the used index. Each of these operations takes 1 to 200 µs. A faulty one never ends |
| Control command | The hardware reads it into one slot. The firmware reads the slot, changes the settings in one step (*commit*), and answers with one status byte. The answer empties the slot. The hardware then writes the byte and returns the chain |
| Settings | One set is active. Filters, number of queue pairs, receive steering, coalescing. A received frame uses the set that is active when its classification starts |
| Restart of the CPU | The firmware can stop at any access and starts again from the beginning. It remembers nothing. The hardware, its queues, the slot and the active settings go on without a change. A change of settings that is not committed is lost |
| Coalescing | One notification for several used chains: after `max_packets` chains, or `max_usecs` after the first one that was not reported |

State of a queue, and the commands of the firmware:

| Command | Given in | What the hardware does |
| --- | --- | --- |
| START | DISABLED, if the queue is enabled and DRIVER_OK is set | The queue runs from the base index of the host |
| STOP | RUN | STOPPING: fetches nothing more and finishes what it has fetched. Then HALTED |
| ABORT | RUN, STOPPING | ABORTING: writes no used element and no used index any more. HALTED when no operation is under way |
| FORCE | ABORTING | HALTED at once. An operation that ends later is cut off from the memory |
| RESUME | HALTED, if the queue is enabled and DRIVER_OK is set | The queue runs on from its own indices |
| RELEASE | HALTED | DISABLED, indices forgotten |

A command in another state, or without its condition, is refused. The firmware learns of
that by an error bit.

Limits that the card promises: a queue stop ends within 60 ms and a device reset within 40
ms, also if one operation never ends. An operation gets 20 ms before the firmware gives
up on it. The firmware never waits inside a pass.

## The cases

Each case has two events, X and Y. Answer it for *X first* and for *Y first*. Times are in
µs. Unless a case says otherwise, all queues run, coalescing is off, `avail.flags` is 0, the
driver follows the standard, and every operation ends in time.

| # | Setup | X | Y |
| --- | --- | --- | --- |
| C1 | One receive chain is fetched, and the write of its bytes is under way. The host has requested a reset | The write ends | The firmware gives ABORT to this queue |
| C2 | As C1 with a transmit chain whose bytes are being read | The read ends | ABORT |
| C3 | A transmit frame is on the cable, its first bit has left. A reset is requested | The last bit leaves | ABORT |
| C4 | The used element of a chain is visible, its used index is not | The index becomes visible | ABORT, because of a reset |
| C5 | A receive write never ended in time. The queue is ABORTING for 20 ms | The write ends after all | FORCE |
| C6 | As C5. After FORCE the reset completes, and the driver starts the queue again. It offers the same buffer, which now holds other bytes | The old write ends | The first new chain is fetched |
| C7 | A transmit queue. The host switches it off | The driver adds a chain and rings the doorbell | The firmware gives STOP. The host switches the queue on again 1 ms later, and the driver does nothing more |
| C8 | The host has switched a queue off, and it is STOPPING with one chain in flight | The host switches the queue on again | The queue becomes HALTED |
| C9 | Coalescing (4, 100). A chain was used at time 0. A second one is in flight until 150. The host switches the queue off | The time 100 is reached | STOP |
| C10 | As C9, but instead of switching the queue off, the host requests a reset | The time 100 is reached | ABORT |
| C11 | Coalescing (8, 1,000,000). Three chains are used and not reported. The fourth has an operation that never ends, and the firmware recovers the queue with STOP, ABORT, FORCE and RESUME. The host asks for nothing | The queue becomes HALTED | The driver sets `avail.flags` to 1 |
| C12 | A control command is in the slot, and nothing of it is done yet. The host requests a reset | The firmware commits the command and answers it | The firmware gives ABORT to the control queue |
| C13 | The command is committed and not yet answered. A reset is requested | The firmware answers | ABORT to the control queue |
| C14 | The command is answered with OK. The write of the status byte is under way. A reset is requested | The write of the byte ends | ABORT to the control queue |
| C15 | There is no reset. The control queue had an operation that never ended, and was aborted while a command was in the slot. The driver still waits for this command | RESUME | The host switches the queue off and on again |
| C16 | A command is in the slot | The firmware answers it | The CPU restarts |
| C17 | A command is in the slot, and the firmware has written half of the new settings | The commit | The CPU restarts |
| C18 | The command is committed, but not answered. Nothing else changes the settings | The CPU restarts | The next received frame arrives |
| C19 | A receive queue is STOPPING because of a stop, and a reset is requested | The queue becomes HALTED | The firmware gives ABORT |
| C20 | The queue is DISABLED and enabled, DRIVER_OK is set. The firmware has read both and is about to give START | START | A reset is requested |
| C21 | As C20, and the host switches this queue off instead | START | The queue is switched off |
| C22 | The link of the card changes while the firmware serves the change before it. It clears the event bit first and reads the link state afterwards | The link changes | The event bit is cleared. The read of the state comes last in both orders |
| C23 | The number of queue pairs is reduced from 4 to 2. A frame that the old settings sent to pair 3 is being written to a buffer there | The write ends and the chain is returned | The driver sees the status byte OK |
| C24 | A received frame is being classified and will go to a queue that is about to stop | The classification ends | STOP |
| C25 | A transmit queue is DISABLED, and the driver has already added a chain | The driver rings the doorbell | START |
| C26 | The reset is reported complete, and DRIVER_OK is not set | The driver rings the doorbell of a queue with new chains | The link of the card goes down |
| C27 | Coalescing is off. A chain of a receive queue becomes used | The driver sets `avail.flags` to 1 | The hardware reads `avail.flags` after the used index is visible |

## The answer to a case

Write one file `docs/verification/stage-3-second-reading.md`. For each case and each order
answer these points. Write *does not apply* where one has no meaning.

| Point | Question |
| --- | --- |
| Chain | Is it returned, never returned, or fetched again? With which used length? |
| Memory | Which bytes of the host may still change, and up to which moment? |
| Notification | How many, and when at the latest? |
| Command | Does the driver get a status? Which one? How often do the settings change? |
| Settings | Which set is active at the end? |
| Refused | Is a command of the firmware refused? What has to happen next? |
| Next | Which commands must follow until the queue or the card is where the host wants it? |
| Basis | The section of the standard with its words. Or *facts above*. Or *my choice*, if neither decides |

If both the standard and the facts allow two results, name both and say which one a driver
can live with. If a result breaks the standard, say so. Do not soften it because the card
seems to be built that way.

## The end

- Commit the answers before you talk about them with anyone. Hand over the branch and nothing else.
- The contract role compares the two versions case by case. Each difference is settled in the specification before the expected results of part 2 are frozen. Neither version counts as the right one from the start.
- `lint` passes. READY names the sections of the standard that you read and every case that you could not finish.
