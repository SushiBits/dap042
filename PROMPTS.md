# Provenance log

Record of how the work in this repository was produced, and by what. Written at
the end of a session that ran from **2026-11-23 to 2026-12-02** against
`SushiBits/dap042`, on Windows.

## Assistant and harness

| | |
|---|---|
| Assistant | An AI assistant using the **Copilot SDK in VS Code**. |
| Harness | VS Code, Copilot SDK agent session. |
| Tools available to the assistant | Shell (PowerShell), file read/write/edit, `grep`/glob search, Git (read and write), a documentation-fetch tool, and a delegated research subagent with web access. |
| Shell environment | Windows; `git`, `curl`, `python`, and the `arm-none-eabi-*` toolchain (`C:\Tools\Embedded`, GCC 15.3.Rel2). No host C compiler was available. |

### What is *not* attested here

The specific backend model and version are selected by the harness, not chosen
or reported by the assistant, and the assistant cannot self-certify them.
Treat this document as an attestation of *process and authorship*, not of a
particular model checkpoint. Commits carry the human author; AI involvement is
recorded in this file rather than in commit trailers.

## Authorship by file

"Human" means written by the repository owner. "AI" means written by the
assistant at the owner's direction. The owner made every design decision; the
assistant drafted code, found defects, and verified results.

| Path | Authorship |
|---|---|
| `include/ringbuf.h` | AI — interface and documentation drafted to the owner's specification |
| `src/ringbuf.c` | Human first draft; AI rewrote `read`/`write` onto `memcpy`, split out `peek`/`skip`, added the failsafes, documented |
| `include/semaphore.h` | Human — type and API |
| `src/semaphore.c` | AI — implementation and documentation |
| `include/systick.h`, `src/systick.c` | **Human**, supplied to the assistant mid-session; reviewed only |
| `src/usbcdc.c` | Mixed — human wrote the USART bring-up, line-coding tables and buffer design; AI added the class requests, `SERIAL_STATE` notifications, break handling, RTS/CTS and the reset trigger, and reconciled a partially-written duplicate |
| `include/usbdefs.h` | Mixed — human's descriptor edits; AI corrected the capability bits and notification endpoint size |
| `src/main.c`, `src/usbhid.c`, `include/usbhid.h` | Mixed — human's loop structure; AI migrated the handoff flags onto `semaphore_t` and added the poll hook |
| `Makefile`, `.vscode/c_cpp_properties.json` | Human — `-DRINGBUF_SIZE=256` |
| `README.md`, this file | AI — drafted from the owner's decisions; commit messages likewise |

## Work performed in this session

Chronologically, the owner's requests were:

1. Rewrite commit messages across the project's history with technical detail —
   done message-only, verified by confirming trees were byte-identical and
   author/committer dates preserved.
2. Annotate the clock tree and HSE part choice; add Doxygen to the
   `dap_config.h` GPIO macros.
3. Bring up USB enumeration and CMSIS-DAP end-to-end, then diagnose a long
   enumeration failure. The cause was hardware/host — the host never observed a
   detach — not firmware.
4. Analyse an external LLM's torture-test handover, implement the protocol
   fixes it called for, and pace the commits.
5. Remove the IWDG, remove bring-up telemetry, and switch the IRQ tables to the
   Python version of `irqn`.
6. Harden CMSIS-DAP edge cases: bound `DAP_SWJ_Clock`, correct `DAP_SWJ_Pins`
   units, read a zero-length sequence as 256 bits, bound `DAP_TransferBlock`,
   refuse `Sequence` requests that would overflow the report, and shape overrun
   responses per command.
7. Add a HSI48 + CRS-trimmed USB clock branch, and a CDC-free HID-only branch.
8. Write the ring buffer, split it into `peek`/`skip`, add silent failsafes, and
   document the object-oriented reading of the header.
9. Implement the CDC function over USART2: enumeration, class requests,
   `SERIAL_STATE` notifications, break, RTS/CTS, and a 1200-baud-touch reset.
10. Extract the cross-context flags into a semaphore type and migrate every flag
    that qualified.

## Verification actually performed

Claimed results in commit messages come from these checks, not from assumption:

- **Builds.** `make distclean && make all` with the project's own flags
  (`-Wall -Wextra`, `-Og -g3`, `-std=gnu17`), asserting zero warnings. Both
  `CDC_USE_CTS` configurations were built.
- **Disassembly.** `arm-none-eabi-objdump`/`readelf` were used to confirm that
  emitted code matched intent: the `PRIMASK` window around test-and-clear, the
  USART reset pulse and `__DSB` barriers, `SBKRQ`/`TCCF` writes, GPIO mode
  switches, and that `ringbuf_read` calls `peek` then `skip`.
- **Descriptor bytes.** USB descriptors were dumped from the linked image and
  parsed field by field rather than read back from source.
- **Differential models.** Ring buffer and semaphore semantics were modelled in
  Python and compared against a reference implementation over hundreds of
  thousands of randomised operations, to show the rewrites were
  behaviour-preserving.
- **Size budget.** `arm-none-eabi-size` after every change; final state
  15 132 of 16 384 bytes of flash.

## Not verified

**Nothing in this session was executed on hardware by the assistant.** No host
C compiler was available, so no unit test was run. Every statement about
runtime behaviour — enumeration, UART throughput, break waveform, RTS polarity,
the reset pulse — is reasoning from the reference manual and the disassembly.
The USB/UART/CDC path, the reset trigger and the ring buffer integration remain
unvalidated on a bench.

## Outside material

- An **external LLM** produced the protocol torture-test handover and the
  overflow fuzzing findings that seeded several fixes. Its claims were checked
  against the source before being acted on; some were rejected as inaccurate.
- A **delegated research subagent** located and cited the AiP74LVC4T774
  datasheet (Wuxi I-CORE, rev B3) and TI SN74AVC4T774 (SCES693I) for the
  level-shifter wiring proposal.

## Corrections made during the session

Recorded because provenance that omits its own errors is not provenance:

- An assistant shell command flattened `include/dap_config.h` to a single line;
  restoring it with `git checkout` then discarded the owner's measured timing
  constants. Both were recovered from VS Code local history and the values are
  now committed.
- The assistant twice claimed something was fixed before checking: a
  `JTAG`-disabled build failure it had actually caused itself, and a `TC`-paced
  break implementation that would have deadlocked the transmitter had `TC` not
  set after a break frame.
- The first pass over `usbcdc.c` did not compile at all (four `return
  usbd_ack` statements in a `void` function), and behind that the USART was
  dead four separate ways. It took three more review rounds and a direct
  objection from the owner before `TE`/`RE` were noticed. The reviews were
  requested as "check again" precisely because the first answer was wrong.
- Three documentation errors introduced by the assistant were corrected:
  `head`/`tail` roles were documented backwards, the free-running index claim
  was wrong, and the capacity was documented as `RINGBUF_SIZE` rather than
  `RINGBUF_SIZE - 1`.

## Reproducing the toolchain

The build requires `arm-none-eabi-gcc`, `make` and Python 3 (the IRQ handler
tables are generated by `contrib/irqn`). See `README.md` for the build, the
size budget and the timing-calibration procedure.
