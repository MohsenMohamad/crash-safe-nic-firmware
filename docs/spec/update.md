# Extension: image update

This extension adds two firmware images, a trial start and automatic return to
the old image. The core project is complete without it. It uses the commit rule
once more, with flash instead of RAM. It exists only in the RV32 build.

## Added hardware

| Item | Definition |
| --- | --- |
| Boot ROM | `0x00010000`, 8 KiB, read-only. Holds the boot stage. The CPU starts here instead of at `0x80000000` |
| Flash window | `0x41000000`, 256 KiB, read-only |
| `0x0E0` FL_ADDR (RW), `0x0E4` FL_DATA (W) | Byte address. FL_DATA appends a word to a 256-byte program buffer |
| `0x0E8` FL_CMD (W) | 1 erase the 4 KiB sector at FL_ADDR, 2 program the buffer at FL_ADDR and empty it |
| `0x0EC` FL_STATE (R) | Bit 0 busy, bit 1 last operation failed |
| `0x0F0` BOOT_BANK (RW) | Written by the boot stage. Bit 0: running bank. Bit 8: this start is a trial, or returns from one |
| `0x0F4` TRIAL_TIMER (RW) | 1 starts a 30 s timer, 0 stops it. Expiry restarts the CPU with cause 1 |
| Event bit 8, FLASH | FL_STATE not busy. Lowest priority |
| ERR_STICKY bit 5 | Flash command while busy, or program across a 256-byte page |

Erase sets a sector to ones and takes 1 ms. Programming clears bits and takes
100 µs. After power loss, each bit touched by an unfinished operation holds its
old or new value, chosen by seed. These times are initial choices. A CPU start
empties the program buffer and stops the trial timer. A flash operation that is
running continues.

With nine event classes the LOP-02 bound becomes 9 × 4 = 36 passes and 37 × 100 µs =
3.7 ms. CCX-05 has no room for that: 70 ms and seven waits of 3.7 ms are 95.9 ms, not
95 ms. The contract of this extension settles it before any code. The other
deadlines hold.

| Flash range | Use |
| --- | --- |
| `0x00000`, `0x01000` | Boot records A and B, one sector each |
| `0x10000`–`0x1FFFF` | Bank 0 |
| `0x20000`–`0x2FFFF` | Bank 1 |

## Image

| Offset | Field |
| ---: | --- |
| 0 | `magic` u32 `0x4E494657` |
| 4 | `header_version` u16 = 1, `interface_version` u16, `record_version` u16, u16 0 |
| 12 | `length` u32 of the payload: 4 to 65,472, multiple of 4 |
| 16 | `fw_version` u32, `hw_id` u32 |
| 24 | `payload_crc` u32, `header_crc` u32 over bytes 0 to 27 |
| 32 | 32 bytes 0. The payload starts at offset 64 |

An image is *valid* if all header fields and both checksums are correct. The
boot stage copies the payload to the start of CPU RAM and jumps there.

- **UPD-14** Every CPU start begins in the boot ROM. The boot stage keeps its stack and data in the last 4 KiB of CPU RAM, so the loaded image equals its payload when it starts.

## Session

| State | IMG_BEGIN | IMG_WRITE | IMG_VERIFY | IMG_ACTIVATE | IMG_CONFIRM |
| --- | --- | --- | --- | --- | --- |
| IDLE | → ERASING | E_STATE | E_STATE | E_STATE | See UPD-05 |
| ERASING | E_BUSY | E_BUSY | E_BUSY | E_BUSY | E_BUSY |
| RECEIVING | → ERASING | Next bytes | → CHECKING | E_STATE | See UPD-05 |
| CHECKING | E_BUSY | E_BUSY | E_BUSY | E_BUSY | E_BUSY |
| VERIFIED | → ERASING | E_STATE | OK | Commit, CPU restart, then TRIAL | See UPD-05 |
| TRIAL | E_STATE | E_STATE | E_STATE | See UPD-05 | Commit, then IDLE |

ERASING ends in RECEIVING and CHECKING ends in VERIFIED. A flash failure or a
failed check in any state leads to IDLE and is shown in IMG_STATUS. A CPU
restart outside a trial returns the session to IDLE, and the client starts
again.

If IMG_ACTIVATE returns E_STATE after a restart, its record was not written and
the client also starts again. Where the table allows them, IMG_BEGIN, IMG_WRITE
and IMG_VERIFY return E_BUSY while FL_STATE is busy. IMG_STATUS is allowed in
every state.

| Code | Command | Request payload | Reply payload |
| --- | --- | --- | --- |
| `0x30` | IMG_BEGIN | 64-byte header | None |
| `0x31` | IMG_WRITE | u32 payload offset, 4 to 128 bytes, multiple of 4 | None |
| `0x32` | IMG_VERIFY | None | None |
| `0x33` | IMG_ACTIVATE | u32 `payload_crc` of the new image | None |
| `0x34` | IMG_CONFIRM | u32 `payload_crc` of the running image | None |
| `0x35` | IMG_STATUS | None | u32 each: session state (0 IDLE, 1 ERASING, 2 RECEIVING, 3 CHECKING, 4 VERIFIED, 5 TRIAL), running bank, active bank, pending bank or `0xFFFFFFFF`, attempts left, bytes received, `payload_crc` of the running image, last failure (0 none, 1 flash, 2 check) |

- **UPD-01** Image commands write only the bank that is not running.
- **UPD-02** IMG_BEGIN refuses an incorrect header with E_IMAGE (9), and another `interface_version`, `hw_id` or `record_version` with E_COMPAT (10).
- **UPD-03** IMG_WRITE accepts only the offset equal to the bytes received so far. Otherwise it returns E_ARG.
- **UPD-04** The header is programmed after the payload checksum has passed. IMG_VERIFY returns E_ARG if bytes are missing.
- **UPD-05** IMG_ACTIVATE and IMG_CONFIRM name their target. If the named image is already on trial or already confirmed, they return OK and change nothing. A name that matches no candidate returns E_ARG.

- **UPD-06** These two commands are answered when their flash commit has finished. Until then the request stays in its slot, and the sweep expects it there.

UPD-05 replaces MBX-04 for these two commands. Their commit is in flash, so it
cannot share a commit with the stored reply.

## Boot record

| Offset | Field |
| ---: | --- |
| 0 | `generation` u32 |
| 4 | `active` u8, `pending` u8 or `0xFF`, u16 0 |
| 8 | `crc` u32 over bytes 0 to 7 |
| 12 | `attempts` u32, not covered by the checksum |

A new record replaces the older or invalid one: erase, program bytes 0 to 7,
program `crc`. `attempts` stays all ones. Each attempt clears its lowest set
bit. Two attempts are allowed, so two cleared bits mean none left.

| Step | Boot stage |
| ---: | --- |
| 0 | Wait until the flash is not busy |
| 1 | Select the valid record with the newer generation. If none is valid, assume active 0 and no pending bank |
| 2 | If a bank is pending, has attempts left and holds a valid image: clear one attempt bit, start the trial timer and start that bank |
| 3 | If a bank is pending otherwise: write a record without a pending bank |
| 4 | Start the active bank if its image is valid. Otherwise, if the other bank is valid, write a record with that bank active and start it |
| 5 | If neither is valid, write FW_STATE 2 and feed the watchdog forever |

IMG_ACTIVATE writes a record with the running bank active and the new bank
pending, then restarts the CPU. IMG_CONFIRM writes a record with the running
bank active and none pending, then stops the trial timer. Any CPU restart during
a trial uses an attempt. LOP-04 and STA-02 apply from the entry of the image,
not to the boot stage.

- **UPD-10** An image that is not confirmed is abandoned after two attempts, whatever it does, as long as it does not write TRIAL_TIMER or flash.
- **UPD-11** Power loss or a CPU restart at any point leaves at least one bank that starts.
- **UPD-12** Before the pending record is valid, the old bank starts. Afterwards the new bank starts until its attempts are used up.
- **UPD-13** Activation, confirmation and return to the old image change neither policy nor host settings, and SYS-03 and SYS-04 hold.

Starts with BOOT_BANK bit 8 set are reported but not counted for HLT-04. The
attempt limit ends a failing trial instead.
