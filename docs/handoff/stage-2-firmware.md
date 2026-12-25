# Stage 2: firmware

Add the control commands to the merged firmware loop. Read the [common
rules](README.md) first. The frozen expectations are merged before you start.

## Scope

- [What exists in stage 2](../plan.md#what-exists-in-stage-2): the new module `settings`, the complete module `ctrl`, two more limits in step 1 of the start sequence, and the sweep of CTRL and TABLE. Nothing of a later stage, also not as an empty function.
- Rules: CTL-01 to 04, CTL-10 to 18, CTL-20 and 21, HIF-02, COA-04 for the settings, TBL-01, 03 and 04, CCX-01 to 06, LOP-03 to 05, SYS-07, TRC-01 for records 4 and 5. CTL-02, CTL-17 and CCX-05 as far as steps 1 to 6 give them.
- [Execution](../spec/firmware.md#control-command-execution), [commands](../spec/host-interface.md#control-commands), [settings bank and command window](../spec/device-interface.md#settings-bank).

## Deliver

1. In one pull request: `firmware/settings.c` and its header, `ctrl`, the sweep and the start sequence. It implements the three new functions of `interface/firmware_units.h`, uses `interface/settings.h` for places, and sets the CMake target property `NIC_STAGE` of `firmware` to 2.
2. The new numbers in `firmware/rv32/baseline.toml` in the same pull request, with the reason. Size, state and stack grow by more than 2%, which is expected here.

The device model of stage 2 is merged first. On the model of stage 1 a command leads
to an access that this model does not know, so your `gate` cannot be green before.
You need nothing from it to write and test your part.

## Exact behavior

| Case | Result |
| --- | --- |
| MAC_TABLE_SET of the [worked example](../spec/host-interface.md#worked-example) | OK. Counts 1 and 2, both overflow bits 0. The same bytes with first count `56 55 55 55`: ERR, no write to TBL_CTL |
| Counts at capacity, and one more | Lists stored. One more in one list: this list empty and its overflow bit on, the other list stored |
| 4,096 bytes, and a truncated command | The length test applies to the first. A truncated MAC_TABLE_SET is OK with both lists empty and both bits on, whatever its counts say. Any other truncated command is ERR |
| RSS_CONFIG with entries up to `P` − 1 and `max_tx_vq` 2 | OK, and the pair count stays. An entry equal to `P`: ERR |
| `indirection_table_mask` `0xFFFF` | ERR. mask + 1 does not fit 16 bits |
| VLAN_ADD of a present identifier | OK, with BEGIN, COMMIT and one more generation, like every OK |
| COAL_RX_SET | Every RX virtqueue below 2`P`, also of a pair that is not in use |
| A command whose feature is not in FEAT_DRIVER | ERR, also if it is truncated |

## Points that follow from the rules

- BEGIN, the edit and COMMIT belong to one pass (TBL-04). So the copy and the edit together stay within 256 accesses. The longest is about 220, for a MAC_TABLE_SET whose second list lies behind the copy.
- The copy is 312 bytes. A MAC_TABLE_SET that is longer always has a list that overflows. Find the second count from the length, and read only the entries that will be stored. A word can hold the end of a count and the start of an entry, and is read once.
- A waiting execution keeps its copy, or what it needs of it, over passes. After a CPU start nothing waits, and the slot decides.
- While a command waits, the sweep expects TBL_OLDEST *not equal* to TBL_GEN. If it finds them equal and TABLE clear, it sets the software-pending bit.
- After CC_DONE the sweep expects an empty slot with the same number.
- The first pass after a start can find a full slot. This needs no code of its own.
- The three functions of `interface/firmware_units.h` are checked for all inputs. Their loops, and those of what they call, stay within 312 rounds, and they use only their arguments and `hal`.
- Record 4 comes once per execution, after the slot is read and before the first write to TBL_CTL or CC_DONE. Record 5 follows CC_DONE in the same pass.

Free choices: the order of reads and writes inside the copy and the edit, whether
unchanged words are written, how a list is stored behind its count, and everything
inside a module.

## Stop and ask

If two sentences of the specification lead to different writes, statuses or
settings, or if a case does not fit 256 accesses or 20,000 instructions.

## Checked by

`gcc`, `clang`, `sanitize`, `static` and `rv32`. Tests of your own go to
`firmware/tests`, with the scripted device extended by the two windows. Do not run
`directed`, `stage 2` or the bounded checks: qualification does, and reports a
failure as rule, stimulus, expected and actual result.
