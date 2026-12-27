# Bugs

This is a list of the real mistakes found in this project so far, in whichever part they
were. Four of them have a page of their own, because they show best how such a mistake
comes about and why it stays hidden:

- [BUG-001](BUG-001.md): a second error raised no event. The specification was wrong.
- [BUG-002](BUG-002.md): the random test could not see a mistake in its own judge.
- [BUG-003](BUG-003.md): a check refused a card that was right.
- [BUG-004](BUG-004.md): the firmware slept through a broken queue. The simulated card was wrong.

| Part | Mistakes |
| --- | ---: |
| Specification and plans | 12 |
| Simulated card and stand-in device | 3 |
| Firmware | 0 in what it does |
| Tests and checks | 18 |
| Tools and CI | 5 |

Most of them were in the specification and in the tests. Those in the specification were
mostly found by reading. Those in the tests mostly came to light when the tests first ran
on the real parts, or when mistakes were planted to see whether the tests notice.

Planted mistakes are not bugs and are not in this list. Neither are questions that the
specification had simply left open. Their answers are in the [decisions](../decisions.md).
Wrong numbers in texts and slips that an author corrected right away are left out too.

## Specification and plans

| Mistake | Found by | Fixed in |
| --- | --- | --- |
| [BUG-001](BUG-001.md): a second error raised no event | Reading, by the author of the card model | [83e819a](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/83e819a), [1eb3be9](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/1eb3be9) |
| If a timer fired at an unlucky moment, it was never set again. The regular check of all registers would have stopped, and the watchdog would have restarted a healthy firmware | Reading, before the first firmware was written | [e22cef4](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/e22cef4) |
| If two queues had news and one event got lost, the other queue could hide the loss | Reading, at the same time | [e22cef4](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/e22cef4) |
| The longest reaction time of 3.3 ms did not count every access that the firmware makes | Reading, at the same time | [e22cef4](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/e22cef4) |
| The same 3.3 ms leave out the time in which the processor computes | Planning the next stages, then measured on the RISC-V build | [dc99576](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/dc99576), decisions 51 and 57, and the firmware in [6245bef](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/6245bef) |
| A time limit for commands behind several stuck transfers was too short, 75 ms for 95 ms | Review of the first draft | [886ed4a](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/886ed4a), decision 7 |
| The allowed order of the firmware modules could not be kept, because two of them needed each other | Review of the first draft | [886ed4a](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/886ed4a), decision 6 |
| The planned search through all event orders saved its state in the middle of a firmware pass, where a part of the state is out of reach | Review of the first draft | [886ed4a](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/886ed4a), decision 1 |
| Three rules were missing: the order of memory accesses next to a running guest, how time passes with a real guest, and what a closed connection means | Review of the first draft | [886ed4a](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/886ed4a), decisions 2 to 4 |
| Clang was expected to warn about a forgotten `break`. It needs an extra flag for that | A test of the compiler | [6cce03e](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/6cce03e) |
| The plan reloaded the network driver by removing a module. In the Ubuntu kernel it is built in | Building the guest image | [34b7a2f](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/34b7a2f) |
| A comment in a shared header contradicted the specification on packets that arrive at the same time | Reading, by the author of the card model | [baf5985](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/baf5985) |

## Simulated card and stand-in device

| Mistake | Found by | Fixed in |
| --- | --- | --- |
| The simulated card let the host report *driver ready* twice, and took over new features the second time | Reading the code against the specification | [84cbede](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/84cbede) |
| The small stand-in device of the Linux test ran in an endless loop if it was given a pipe with a closed end in place of an event counter | Its author, while planting mistakes by hand | [3ebb33a](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/3ebb33a). It was fixed before that commit, so the faulty version is not in the history |
| [BUG-004](BUG-004.md): if an arriving packet raised an event, the simulated card woke the firmware too late | The first run of the queue tests on the real card model | [01d0606](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/01d0606) |

## Firmware

No mistake in the behavior of the firmware has been found so far. That says less than it
sounds. The firmware is still small, about 1,300 lines, and it was written from a very
detailed specification. It starts its packet queues now, but it cannot stop them yet. A crash
under live traffic does not exist yet either.

Two mistakes kept it from building before it was first committed. A structure had unused
bytes in it, which a compiler flag forbids. And a 64-bit shift needed a library function that
the RISC-V build does not have, which the job `rv32` reported. Only the notes of that work
mention them. The history does not show them.

## Tests and checks

| Mistake | Found by | Fixed in |
| --- | --- | --- |
| [BUG-002](BUG-002.md): the random test never sent the commands that would show a mistake in the reference model | Planting a mistake | [4cfce0e](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/4cfce0e), [15dda5f](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/15dda5f) |
| [BUG-003](BUG-003.md): a check refused a card that was right | Reading | [2a510b5](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/2a510b5) |
| A formal proof and the reference model forgot that every command needs the control queue feature. The proof refused firmware that was right | The first run on the real firmware | [8f55002](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/8f55002) |
| Eight tests sent a mailbox request of 4 bytes. The smallest legal one has 20 | The first run on the real parts | [606ba36](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/606ba36) |
| Two tests would have failed as soon as a later stage added its part | The final check of stage 1 | [606ba36](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/606ba36) |
| A planned test did not allow the firmware to feed its watchdog | Reading | [e22cef4](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/e22cef4) |
| The plan for one check forbade the card to answer a broken command as long as a packet used old settings. Only a good command has to wait for that | Reading | [5d803bd](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/5d803bd) |
| The test plan of stage 2 had no test for a command that has to wait | Reading | [d9498d4](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/d9498d4) |
| The checks accepted packets that share a time in a wrong order | Reading | [b487334](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/b487334) |
| Some tests asked for settings words that do not exist | Reading | [9702758](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/9702758) |
| If a test stopped early, the findings of the checks were not printed | Planting a mistake | [e658a04](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/e658a04) |
| Some tests waited for the right result before they counted as run. With wrong firmware they gave no verdict instead of a failure | Planting mistakes | [6b01322](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/6b01322) |
| Three kinds of mistakes in the event loop and the timer went unnoticed, because no test created the situation | Planting mistakes | [85f195d](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/85f195d) |
| Several limits were never tried with the first value outside them | Planting mistakes | [b367e40](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/b367e40) |
| The checks read behind the end of a table if the card reported impossible sizes | The final check of stage 2 | [b367e40](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/b367e40) |
| Some descriptions of planted mistakes contradicted each other or named the wrong place | Running the planted mistakes | [d956b2f](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/d956b2f), [e0eeeb7](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/e0eeeb7) |
| If the card crashed in a random run, the result was *no verdict* instead of *failed* | Comparing with the documentation | [20c7df4](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/20c7df4) |
| A random run was repeated to show that it always gives the same result, but both runs had the same memory layout. A dependence on addresses could not show | The final check of stage 2 | [6209ecb](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/6209ecb) |

## Tools and CI

| Mistake | Found by | Fixed in |
| --- | --- | --- |
| Tests that ran at the same time wrote to the same report file, so one failed now and then | A random failure, then reproduced | [3356dc7](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/3356dc7) |
| One test of the tools expected that no firmware exists yet, and failed as soon as it did | The first branch with firmware | [1a8208b](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/1a8208b) |
| The tests could not be linked once all parts existed, because two libraries need each other | Trying it with stand-ins for the parts | [1a8208b](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/1a8208b) |
| The cache for clang-tidy stored nothing on GitHub, because the user has no name in the container there | The first run on GitHub | [34a9f99](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/34a9f99) |
| The clang-tidy jobs also check files of each other, 261 checks for 165 files | Looking for the reason of a slow job | [269197c](https://github.com/MohsenMohamad/crash-safe-nic-firmware/commit/269197c) |
