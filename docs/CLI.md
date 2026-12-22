# Syntheon command line

Use the same Syntheon executable as the desktop app. Add `-c` to run a
benchmark without opening a window. The CLI never reads stdin. If the PC
looks busy, it warns and continues.

## Starting it

**Windows:** Open **Command Prompt (`cmd.exe`) as administrator**, in the
folder that contains `Syntheon.exe`. It's a windowed executable, so use
`start /wait` to wait for it and read its exit code. The empty quoted string
is the window title, not an argument to Syntheon.

```cmd
start "" /wait ".\Syntheon.exe" -c -t cpu -s cpu.int -n -j -o "result.json"
echo %ERRORLEVEL%
```

**Linux:** Run as your normal user, not with `sudo`. The CLI doesn't call
`pkexec` or read privileged memory-module details. On a host with no
`DISPLAY` or `WAYLAND_DISPLAY`, it starts offscreen and reports GPU as
`not_available`; use a desktop session for GPU benchmarks. To use an AppImage
without FUSE, set `APPIMAGE_EXTRACT_AND_RUN=1`. In this example, use your
downloaded AppImage's filename in place of `Syntheon.AppImage`. On a headless
host, the second command writes a GPU unavailability result and exits `3`.

```sh
APPIMAGE_EXTRACT_AND_RUN=1 ./Syntheon.AppImage --list
APPIMAGE_EXTRACT_AND_RUN=1 ./Syntheon.AppImage -c -t gpu -j -o result.json -n
```

## Switches

Run `--help` for the executable's switch list and `--list` for the options,
sub-tests and availability it sees on this PC.

| Short / long | What it does |
|---|---|
| `-h` / `--help` | Show help. Use alone; doesn't open settings or History. |
| `-V` / `--version` | Show the app version, build and result schema version. Use alone; doesn't open settings or History. |
| `-l` / `--list` | Probe the PC and show tests, sub-tests and settable options with their defaults and allowed values. Reads settings without opening History or starting a benchmark. |
| `-c` / `--cli` | Required for benchmark runs. |
| `-t` / `--tests` *IDs* | Pick `cpu`, `ram`, `storage`, `gpu`, `npu`, or `all`. `all` selects the five built benchmarks, not the coming-later tests. |
| `-s` / `--subtests` *test.subtest* | Limit a test to named sub-tests. Implies the parent test; may be repeated. |
| `-p` / `--set` *test.option=value* | Override a settable option for a selected test; repeat for distinct options. For Storage, `storage.drive` must be one of the drives shown by `--list`. |
| `-j` / `--json` | Write [result JSON](schema/README.md) to stdout unless `-o` is set. Human messages go to stderr. |
| `-o` / `--output` *file* | Write JSON to the named file instead of stdout. Requires `-j`. The parent directory must exist and be writable; links and junctions are refused. |
| `-r` / `--raw` | Include the raw measurement windows the selected tests emit. Requires `-j`. |
| `-n` / `--no-history` | Remove this run's History entry after clean completion and successful output, if requested. |
| `-q` / `--quiet` | Suppress normal run progress and success summaries. Warnings, failures and NPU setup messages may still appear. |
| `-f` / `--npu-fetch` | For a selected NPU test, install the pinned runtime and download the pinned model pack when needed. |
| `-A` / `--accept-amd-license` | Accept the [AMD Ryzen AI runtime license](https://ryzenai.docs.amd.com/en/latest/licenses.html) for this invocation. Requires `-f`. |
| `-Q` / `--accept-qualcomm-license` | Accept the Qualcomm runtime terms for this invocation: [GenieX BSD-3-Clause](https://github.com/qualcomm/GenieX/blob/main/LICENSE) and the QNN terms in `Qualcomm_LICENSE.pdf` in the runtime package. Requires `-f`. |

**Selection.** Give `-t` once; separate IDs with spaces or commas (`cpu ram`
or `cpu,ram`). `-s` also accepts spaces or commas. For example, `-s cpu.int`
runs just CPU integer; `-t cpu -s ram.bandwidth` runs full CPU and only RAM
bandwidth. Naming every selectable sub-test of a test is equivalent to a
full run of that test when all are available. A narrower selection reports
its sub-scores but no test total. **Storage sub-tests run on their own aren't
comparable with the same sub-tests in a full Storage run.** The full run's
earlier writes leave the drive in a different state.

**NPU setup.** Without `-f`, there is no automatic install or download. With
it, accept a vendor's terms only if you agree to them. The vendor flag is
needed when installing or replacing that vendor's runtime, not for an
already installed runtime or a pack-only download. Acceptance isn't saved.
Missing prerequisites, including a driver or Linux AMD memory-lock setup,
can still leave the test unavailable.

**History.** The CLI uses the same local History as the desktop app. Even
with `-n`, it records the run while in progress for crash recovery. An
interrupted run can stay in History. If writing JSON to stdout or a file
fails at the end, any History entry for the run is kept. `-n` does not redact
or delete your JSON output.

## Exit codes and common errors

| Code | Meaning |
|---|---|
| `0` | Success; a selected subset can succeed with sub-scores and no test total. |
| `1` | Test error, test timeout, or application failure. |
| `2` | Invalid arguments. Check `--help` and use `--list` to check this PC's option values. |
| `3` | A requested test or explicitly named sub-test was unavailable. Other tests can still run; check the result statuses and reasons. A built-in gap such as the lack of object detection on AMD NPUs does not by itself fail a scored full NPU run. |
| `4` | Interrupted. A graceful stop during measurement can write partial JSON; a forced kill cannot. |
| `5` | Another instance has this History open. Close the desktop app or wait for the other run. |
| `6` | JSON could not be written to stdout or to the `-o` file. Check the stdout destination or the output path and permissions. |
| `7` | A Linux run or list command was refused because it was started as root. |

Run outcomes take precedence in this order: `4`, `1`, `3`, `0`. A final
JSON write failure overrides the outcome with `6`. Early failures may leave
no JSON at all, and a failed stdout write can leave partial JSON. Check the
process exit code before reading the result.
On Windows, an elevation refusal from the OS is a launch failure, not a
Syntheon exit code.
