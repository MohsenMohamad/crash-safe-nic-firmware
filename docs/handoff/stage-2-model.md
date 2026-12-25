# Stage 2: device model

Add the settings bank, the command slot and the receive classifier to the merged
device model. Read the [common rules](README.md) first. The frozen expectations are
merged before you start.

## Scope

- [What exists in stage 2](../plan.md#what-exists-in-stage-2): CC_DONE, TBL_CTL with all three commands, both windows, packets from arrival to the end of classification, the configuration space, for both profiles. Anything else stays a recorded fault.
- Rules: TBL-01, TBL-03, DEV-03 for the open transaction, DEV-04, RXC-01, RXC-02, CTL-21 to 24, BEH-01 for packets. HIF-04 stays out, because nobody is notified before stage 3.
- [Settings bank](../spec/device-interface.md#settings-bank), [classification](../spec/host-interface.md#receive-classification), [configuration space](../spec/host-interface.md#configuration-space).

## Deliver, in this order

1. The level of FATAL is the [value of ERR_STICKY](../spec/device-interface.md#events) (decision 33). The merged model sets the bit only when the register changes between 0 and not 0. This is a change of its own, with its own test.
2. The windows, the bank, the slot, and the new members of `PowerOn`.
3. `receive`, `read_config` and `active_word` of `interface/testbench.hpp`, with the three new kinds of entry.
4. The CMake target property `NIC_STAGE` 2 on `model` and `machine` in the pull request that completes the part.

Your pull requests are merged before the firmware of stage 2. The merged firmware of
stage 1 runs on your model without a change: it never writes CC_DONE or TBL_CTL.

## Exact behavior

| Case | Result |
| --- | --- |
| BEGIN, writes, COMMIT with no frame | TBL_GEN + 1, TBL_OLDEST equal, no TABLE event. The window shows the new active bank |
| The same while a frame holds g | TBL_GEN = g + 1, TBL_OLDEST = g, TABLE set at the COMMIT and again when the frame ends |
| TBL_GEN preset to `0xFFFFFFFF`, a frame held, COMMIT | TBL_GEN 0 and TBL_OLDEST `0xFFFFFFFF`. The oldest is not the smallest number |
| COMMIT or a settings write without BEGIN | Only bit 1 of ERR_STICKY and FATAL change |
| BEGIN inside a transaction | Bit 1. The transaction stays open with its shadow |
| CPU restart inside a transaction | The transaction is gone, the active bank, the slot and TBL_GEN stay |
| CC_DONE with the right number | CC_STATE 0, CC_SEQ stays, CTRL set. The same write again: bit 3 |
| Frame at the time of the COMMIT access | It arrives after the access and uses the new bank |
| MAC address changed by COMMIT | `read_config` shows all six new bytes from the COMMIT on |
| Broadcast frame, 14 bytes, type `0x8100` | Untagged, no hash type. Without RSS pair 0 |
| The [hash check](../spec/host-interface.md#rss_config) of the specification, RSS off, 4 pairs | `0x51ccc178` mod 4: pair 0. As an IPv4 fragment `0x323e8fc2` mod 4: pair 2 |

## Points that follow from the rules

- A frame takes everything that decides its fate at the start of its classification: bank, link and FEAT_DRIVER. A copy of the needed values is as good as a reference to the bank, but the generation stays held until the end.
- Two banks are enough, because BEGIN is refused while an old generation is held.
- The device never repairs settings. It stores what is written, reserved bits as 0. A value that no command allows must not lead to an access outside your own objects. The result of such a frame is free.
- An access to a window offset that the table does not list, also one above the size of the profile, is a fault. So is a write to the command window.
- Bytes behind a command are free, but the same in every run.
- Frames are recorded at their times: `classify_begin` and `classify_end`, with their numbers. Between them other entries can come.
- DEFAULTS sets the [reset values](../spec/host-interface.md#reset) in the shadow and keeps the MAC address. Power-on starts with these values and the factory address.
- All state that changes stays in the one object that can be copied, frames in classification included.

Free choices: everything inside `model/`, and the values of words that are no
settings after DEFAULTS or COMMIT.

## Stop and ask

If two sentences of the specification give a frame two results, or two orders of the
record.

## Checked by

`gcc`, `clang` and `sanitize`. Tests of your own go to `model/tests`, with your own
stand-in for the firmware. Do not run `directed` or `stage 2`: qualification does, and
reports a failure as rule, stimulus, expected and actual result.
