# Review of the ring order functions

Rule [VHU-07](../spec/host-interface.md#vhost-user-mapping) needs three memory
orders. No test here can show a weak one, so the functions in
`adapter/ring_order.hpp` are reviewed by hand. A change to that file, to their
callers in `adapter/split_ring.cpp` and `model/`, or of a compiler version needs a new
review. Stage 3 repeats it with the real device model.

Reviewed on 2026-12-25 with GCC 15.2.0 and Clang 21.1.8, x86-64, presets `gcc`
and `clang` (`-O2`), from the output of `objdump -d` for `split_ring.cpp`. The function
`read_used_index` and its caller in `model/queues.cpp` came later. They were reviewed in
the same way on 2026-12-27. Everything else waits for the end of stage 3.

| Function | Order in the source | Compiled code, both compilers |
| --- | --- | --- |
| `read_available_index` | Acquire load | One plain 16-bit load. x86 keeps loads in order |
| `write_used_index` | Release store | One plain 16-bit store. x86 keeps stores in order |
| `read_available_flags` | Sequentially consistent fence, then a relaxed load | `lock or` on the stack, then one 16-bit load. The locked instruction is a full barrier |
| `read_used_index` | Relaxed load | One plain 16-bit load |

| Checked in the callers | Finding |
| --- | --- |
| `fetch` reads the available index once, before the ring entry and the descriptors | Yes. The pending count uses that one value |
| `read_chain` copies a descriptor once and checks the copy | Yes. Two 8-byte loads into registers, no second load |
| `complete` writes the used element before the used index | Yes. One 8-byte store, then the 16-bit store |
| `complete` reads `avail.flags` after the used index, behind the barrier | Yes. Store, `lock or`, load |
| Received bytes are written before the used index | Yes. `write_bytes` runs before `complete`, and the release store covers it |
| START reads the used index once, and nothing else reads it | Yes. `start_queue` has the only call and keeps the value in the device |
| The used index needs no order | Yes. The driver sets it before the message that enables the queue, and START comes after that message. Then only the device writes it |
| Another access to ring indices or `avail.flags` | None. `shared_field` in `split_ring.cpp` is the only way to them |

Not shown: any processor other than x86-64. The source has the orders of the C++
memory model, which hold on every target, but no other compiled code was read.
