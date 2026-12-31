# From a red job to the cause

This page follows one failure from the summary of a job to the line of code. The mistake
is a planted one, because the random runs have not yet found a real one in the firmware:
removing a VLAN filter that was never set must succeed, and here it is answered with an
error.

The job `selftest` runs the commands of this page in their order, and compares what they
print with the texts below. It accepts other numbers, because times, counts and hashes
change with the firmware. `...` stands for text that was left out.

## Read the summary

A red random run names the seed, the profile and the check that failed:

```text
FAIL seed 31 primary: ...
  CHECK CHK-ACK | CTL-15 | entry 10929 at 153785847 ns | CC_DONE for VLAN_DEL | expected 0x00000027 | actual 0x00010027 | ...
```

| Part | Meaning |
| --- | --- |
| CHK-ACK | The [check](verification/plan.md#continuous-checks) that failed |
| CTL-15 | The rule of the [specification](spec/README.md) that is broken |
| Entry 10929 at 153785847 ns | The place in the record of the device, and its virtual time |
| CC_DONE for VLAN_DEL | What was compared: the answer to the command VLAN_DEL |
| Expected, actual | Bits 23 to 16 are the status. The firmware has answered 1, an error |

The artifact of the job has the files of each failure, by profile and seed.

## Build it

The tools are in the project image. This opens a shell in it, in the root of the repository:

```console
docker run --rm -it --user "$(id -u):$(id -g)" --env HOME=/tmp \
    --volume "$PWD:/work" "$(ci/image.sh)" bash
```

For the example, build a copy of the repository with the planted mistake. For a real failure,
check out the commit of the red job and build only.

```sh
git clone --quiet . build/example
cd build/example
git apply tests/defects/stage2/F-51.patch
cmake --preset gcc
cmake --build --preset gcc --target random_host
```

## Repeat it

A run depends on nothing but its seed. The same commit fails in the same way on every
machine, so the seed of the red job is enough. This page runs all eight seeds of the job:

```sh
build/gcc/host/random/random_host run --profile primary --steps 20000 --seeds 17,31,53,71,97,131,193,257
```

```text
FAIL seed 31 primary: 1333 steps, ...
  CHECK CHK-ACK | CTL-15 | entry 10929 at 153785847 ns | CC_DONE for VLAN_DEL | expected 0x00000027 | actual 0x00010027 | shrunk from 1065 to 1 steps in 88 runs
  files: build/random-host/primary-31
```

The last line is the directory with the files of this run. With a later firmware other seeds
may find the mistake. Then take the directory that your report names in place of
`primary-31`. The job `selftest` does the same.

## Shrink it

The program has done this already. It leaves out steps as long as the same check still
fails, and here 1 step of 1,065 is left. `replay.jsonl` has all of them and
`shrunk.jsonl` the rest. From now on use the short one:

```sh
build/gcc/host/random/random_host replay build/random-host/primary-31/shrunk.jsonl --save build/run
```

```text
CHECK CHK-ACK | CTL-15 | entry 162 at 11200 ns | CC_DONE for VLAN_DEL | expected 0x00000001 | actual 0x00010001 | the recorded failure
result: FAIL
```

So it takes a single command right after the start. Nothing that happened before matters.

## Read the timeline

`--save` has kept the trace of the firmware and the record of the device. The
[timeline](automation.md#trace-timeline) puts them side by side, and this is its place at
11.2 µs:

```sh
PYTHONPATH=tools python3 -m nict trace build/run/firmware.bin
```

```text
   0.000007                                                              event CTRL is set
   0.000010       8  control command: class = 2, command = 1 (VLAN_DEL)
   0.000010       9  command completed: status = ERR (1)
```

The card delivers the command once, and the firmware reads it as VLAN_DEL. So the command
arrived intact and in time, and the decision for ERR was made in the firmware. If the last
line were missing, the question would be what the firmware was waiting for. If it said OK,
the mistake would be behind the firmware.

## Read the packets

This failure has no packet in it. If one is lost, altered or in the wrong queue, look at
the cable:

```sh
build/gcc/host/random/random_host replay build/random-host/primary-31/shrunk.jsonl --capture build/run/wire.pcap
```

Wireshark and tcpdump open the [file](automation.md#packet-capture). Its times are those of
the timeline. The option comes with part 3 of stage 3, and `selftest` runs this command from
then on.

## Stop in GDB

The firmware writes registers only through `device_write32`. So a breakpoint there, with the
address of a register as its condition, stops at the wrong value wherever it comes from.
CC_DONE is at `0x400000A8`, as the [register map](spec/device-interface.md#global-registers) says. The
program replays in a child process, and GDB has to follow it.

```sh
gdb -quiet -batch \
    -ex "set follow-fork-mode child" \
    -ex "break device_write32 if address == 0x400000A8" \
    -ex "run" \
    -ex "print/x value" \
    -ex "backtrace 1" \
    --args build/gcc/host/random/random_host replay build/random-host/primary-31/shrunk.jsonl
```

```text
Thread 2.1 "random_host" hit Breakpoint 1, device_write32 (...
$1 = 0x10001
#0  device_write32 (address=...1073741992, value=...65537) at ...
```

`0x10001` is the wrong value of the CHECK line. Leave out `-batch` to stay at this point.
Then `backtrace` shows the way from the main loop to this write, `up` goes along it, and
`print` shows what the firmware knew. The virtual time stands still in the meantime, so no
deadline expires.

## Fix it

The short run is also the test of the fix. The program has changed now, so it must be told
that this is intended:

```sh
git checkout --quiet firmware
cmake --build --preset gcc --target random_host
build/gcc/host/random/random_host replay --other-program build/random-host/primary-31/shrunk.jsonl
```

```text
result: PASS
```

A fix of the project comes with its shrunk replay file
([AUT-41](automation.md#ci-tiers)), and a real mistake gets a line in the
[list of bugs](bugs/README.md).
