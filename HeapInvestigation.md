# Heap investigation

## Current evidence (2026-12-16)

The 8-race automatic heap-dump run is in `build/heap-soak/20261216-124922/build/redline.log`.

- No heap-exhaustion crash occurred during those eight races.
- At the first results screen there were 927 live guest blocks; at the eighth, 1,550.
- The largest free range shrank from `0x20000` (128 KiB) after race 1 to `0x4F000` (316 KiB) after race 8, with roughly 30 MiB total free. This confirms that total free memory can coexist with poor large-block availability.
- Between results screens, `thread-stack` accounted for roughly four additional 64-KiB guest stacks per race. Other growth was mainly in `contiguous`; `virtual` reservations rose early and then largely stabilized.

These observations show cumulative live allocations and fragmentation, but do not alone prove that the stack blocks are leaks: they could belong to threads that remain alive, or to an intentional guest lifetime. The next run adds stack address, size, thread ID, and termination logging, and releases a guest thread's kernel stack on host-thread exit so the next run can verify the lifecycle directly. Review that freeing behavior carefully before treating it as a production fix.

## Next diagnostic run

Use three races. For each guest thread, compare `[thread] created ... stack=... size=...` with `[thread-stack] exit ... stack=... size=...` and the heap map. Any created stack without an exit record belongs to a still-running/suspended thread or an abnormal exit. A stack address still present in later maps after its exit record indicates the free path did not reclaim it.

## Three-race lifecycle run (2026-12-16)

Log: `build/heap-soak/20261216-131849/build/redline.log`.

The runtime was built with `[thread] created ... stack=... size=...` and `[thread-stack] exit ...` diagnostics. It also frees a guest kernel stack when its host guest-thread procedure returns.

- The run completed three races without heap exhaustion.
- It logged 17 guest-thread creations and 13 host guest-thread exits by the final results screen. The four without exit records were still live/suspended at the time of the dump, so the count difference alone is not proof of leaked stacks.
- The 4 additional stacks per race pattern from the earlier run was not reproduced as four persistent exits per race. Most short-lived loader threads reuse the same stack addresses (for example `03274000`, `049A0000`, `043E3000`), and each has a matching exit line.
- Result-screen heap snapshots: blocks 921 / 1007 / 1088; `live` 0x3614740 / 0x3E144C0 / 0x3E12200. The second-to-third increase is modest (~0xD740 bytes) and live bytes slightly fall from race 2 to 3, while block count increases. This suggests small persistent allocations and allocator fragmentation, not a large per-race stack leak in this run.
- On this build, `thread_proc` calls `guest_free(stack)` after the guest thread returns. The allocator did reuse released stack ranges. This is diagnostic work plus a tentative lifecycle fix; test longer and inspect the exit-vs-live stack map before concluding all thread stack ownership is correct. Guest-created suspended threads that never run will not reach `thread_proc` and therefore are not freed by this path.

## Reproduction run 2 (three races)

Log: `build/heap-soak/20261216-134023/build/redline.log`.

- Three races completed, with no exhaustion.
- Result-screen live blocks: 931, 1,025, 1,125. The next-load snapshots dropped to 889 and 1,012 respectively, so some transient blocks are released; the settled count nevertheless trends upward.
- Largest free blocks at results were 0x20000, 0x2F000, 0x2F000. About 29 MiB remained free overall, but only two ranges could satisfy a small 4-KiB request with 64-KiB alignment at each result snapshot.
- Loader thread stacks were repeatedly reused at the same guest addresses; short-lived thread create/exit records paired. Four threads remained without exit records at the final snapshot, so these may be still-live worker threads. This does not support a simple claim that every race leaks four stacks.
- Thread-stack freeing was enabled in this diagnostic build. No crash or invalid-free symptom appeared during these three races. This test remains preliminary; longer runtime and dormant/suspended-thread ownership still need checking.

An eight-race confirmation run was started at `build/heap-soak/20261216-135134`; append its results here once it finishes.

## Eight-race confirmation (2026-12-16)

Log: `build/heap-soak/20261216-135134/build/redline.log`.

- All eight races completed; no heap exhaustion.
- Result-screen live blocks rose 928 -> 1,013 -> 1,098 -> 1,183 -> 1,267 -> 1,354 -> 1,439 -> 1,525: a strikingly regular net +~85 blocks per race. Most are small `other` allocations (the earlier diff showed ~80 new tiny blocks per race); a smaller share are `contiguous` and `virtual`.
- Live bytes at results barely change after race 1: about `0x3CB`xxxx, around 60 MiB. Thus this is mainly block-count growth / small-object retention, not a large-byte leak.
- At the same time the largest raw free block remains tiny (roughly 0x1F000-0x2F000 at results), while total free space is about 29 MiB. Only 2-3 free ranges can fit a small allocation with 64-KiB alignment at result screens. Coalescing is working; occupied blocks separate the holes.
- Thread lifecycle: 37 guest threads created, 33 exit records by the final results screen. The short-lived loaders repeatedly reuse `03274000`; racing worker stacks are also freed after their corresponding exit. The four threads without exit records match the expected long-lived runtime/game workers; they are not evidence of one new stack leak per race. The stack-free change removed the stack-growth pattern from the earlier run.
- Across the eight results, live bytes stay close to 60 MiB but the top grows into the `0x62-0x62` million range and aligned-fit capacity degrades. That points to placement/lifetime fragmentation from many small persistent allocations alongside a few large contiguous regions, rather than monotonically increasing payload size.

### Updated diagnosis

The repeatable +~85 small blocks per race is the strongest lead. Next instrument allocation/free caller and size for `other` (especially small blocks), then diff the same addresses/callers across race cycles. Stack leak is not currently supported by this run. Increasing the RAM ceiling would postpone exhaustion but not restore large aligned holes. Do not introduce heap compaction: guest pointers make moving live allocations unsafe. Consider reserving a high-address arena for very large contiguous/64-KiB-aligned requests only after identifying their lifetimes and preserving the emulated Xbox address layout.

## Small `other` allocation journal (2026-12-16)

Three-race run log: `build/heap-soak/20261216-141636/build/redline.log`.

- Journal captured 492 small `other` allocations (<= 4 KiB) and **zero frees** in this run. The repeated objects are predominantly 0x20-byte allocations.
- Allocation callers: `0x003F5766` (198), `0x003F5511` (147), `0x003F54ED` (139), `0x003F57BD` (5), and two one-off callers. These addresses account for 489/492 allocations. This concentrates the per-race growth into three nearby guest functions rather than thread stacks.
- The log shows calls, not yet semantic ownership. The next step is resolve these guest addresses to function names/source and inspect their allocation/free paths; a zero-free journal is suspicious but can also mean objects intentionally live for the process lifetime or are freed through an allocator path not using `guest_free`.
- The alloc site `0x003F3279` produced a 0x1000 block, so include this caller in the next trace if the target is to understand small-object accumulation.

## Automated three-race run after DirectSound release fix (2026-12-16)

Log: `build/heap-soak/20261216-145022/build/redline.log`.

Compared with pre-fix automated three-race run `20261216-134023`, result-screen live block counts changed from 931 / 1,025 / 1,125 to 827 / 833 / 835. This removes the prior ~94-block-per-race growth almost entirely. Live bytes remain near 0x3CAxxxx across results, indicating that released DirectSound object metadata was accumulating many small blocks rather than large byte volume. The after-fix CUILoadGame counts were 729 / 749 / 782, also far below the pre-fix 764 / 889 / 1,012 trajectory at corresponding load phases (minor differences from save/menu state and track selection).

The largest free range is still small at race results (0x20000-0x2F000), with only 2-3 ranges meeting the small 4-KiB/64-KiB-aligned-fit metric. Thus the DirectSound leak was a real per-race heap/block leak and is now largely stopped, but it does not explain all fragmentation. Remaining next targets: persistent allocations in other/contiguous/virtual categories and virtual-region placement/lifetime. The run did not reproduce a crash.

## Virtual allocation layout and HEAPSTOP correction (2026-12-16)

The diagnostic run `build/heap-soak/20261216-151812/build/redline.log` stopped on a false positive. `HEAPSTOP` only searched reusable free ranges and forgot the unallocated tail above `g_heap_top`. At that stop the top was `0x05601000`, leaving `0x029FF000` (~42 MiB) contiguous to the 128 MiB guest RAM limit. The requested `0x4B8000` / 64 KiB-aligned region fit there, so this run did **not** show an allocation failure. The trigger now also checks the aligned heap tail.

The snapshot showed 457 live `virtual` blocks totaling `0x9F3000` bytes. A separate static check and the newer trace refine the caller behavior: at `0x00267332`, Forza forwards all arguments to `NtAllocateVirtualMemory`; the underlying requests often have flags `0x901000`. This is `COMMIT | NOZERO | TOP_DOWN`, so XAPI asks for 4 KiB pages top-down. Our handler ignores these flags and forces each new reservation to 64 KiB alignment in the same upward-growing heap. That wastes up to 60 KiB per page and places them at the wrong end of the guest range. Xenia's XDK-compatible memory implementation uses 4 KiB pages by default, switches to 64 KiB only for `X_MEM_LARGE_PAGES`, and honors `X_MEM_TOP_DOWN`. The earlier 4 KiB alignment experiment changed only alignment, not direction or the separate guest virtual arena, so its free-list crash does not validate our current 64 KiB policy.

The kernel VM trace previously filtered out requests below 1 MiB, hiding the reserve/release lifecycle of those 4 KiB blocks. It now records all VM reserve, commit, decommit, release, and unmatched-release calls when `HEAPDUMP=1`.

## VM lifecycle trace and current root cause (2026-12-16)

Run: `build/heap-soak/20261216-153407/build/redline.log`. The car got stuck against a wall during race 1, so I closed the isolated game; it completed no races and did not hit heap exhaustion. The VM trace before that point is still useful.

- XAPI made 796 4 KiB allocation calls through `0x00267332`, with type `0x901000` (`COMMIT | NOZERO | TOP_DOWN`); the `NtFreeVirtualMemory` wrapper at `0x00267360` released 281 regions. There were no unmatched `MEM_RELEASE` calls. At the final snapshot, 515 regions remained reserved. This is XAPI retaining those allocations or heap backing, not evidence that our release handler dropped valid release calls.
- Across the full trace there were 819 reservations, 297 releases, 1,289 commits, and 1,021 decommits. Replaying those events leaves about `0x1233000` (18.2 MiB) of still-reserved virtual address space, of which about `0x710000` (7.1 MiB) is decommitted. Decommit must keep the virtual address reservation; counting those bytes in the VM-region map is therefore correct for address-space accounting. The runtime has no independent guest physical-page allocator, so it cannot yet model the physical-memory pages released by decommit. That is a fidelity gap, but this trace alone does not prove a 7.1 MiB physical leak or explain virtual-address fragmentation.
- Small XAPI regions are each placed on 64 KiB boundaries even when they request 4 KiB. That is both the wrong granularity for these requests and the wrong direction for `TOP_DOWN`. Other block types then fill the skipped space, so later releases cannot recover a large contiguous range for XAPI?s 4.7 MiB request.
- The failing `0x4B8000` request has return address `0x0026CAE4` and allocation wrapper caller `0x002FB568`; static disassembly shows it is an XAPI heap/segment path issuing `NtAllocateVirtualMemory` with a null base. In the sampled run, its flags were `0x801000`; the 4 KiB page calls used `0x901000`. The request is a virtual allocation. Whether the Xbox-specific `0x800000` flag imposes a physically contiguous backing requirement remains to be confirmed, so do not treat a 4.7 MiB physical-contiguity requirement as established.

### Diagnosis and next implementation step

The strongest confirmed bug is the VM allocator contract mismatch: the runtime collapses guest virtual address placement and guest RAM backing into a single upward first-fit heap, always aligns VM reservations to 64 KiB, and ignores `X_MEM_TOP_DOWN`. Forza repeatedly asks for small top-down 4 KiB allocations, but receives low, 64 KiB-spaced addresses. This fragments the same low address range needed by the later 4.7 MiB allocation. `MEM_DECOMMIT` accounting is a separate fidelity gap: reservations must remain, while physical backing should be released in a distinct page allocator. `HEAPSTOP` also used to miss the free heap tail; that diagnostic bug is fixed.

Next, implement page-sized VM reservations in a separate guest virtual arena and honor `X_MEM_TOP_DOWN`; keep the existing physical alias/contiguous allocator independent. Track commit state per reserved page, honor `X_MEM_NOZERO`, and validate fixed-base commit/decommit/release ranges. Then soak-test the standard car and compare address maps. Do not infer physical contiguity from `0x800000`; it is `X_MEM_NOZERO`.

## XAPI VM placement fix and validation (2026-12-16)

The diagnosis and proposed next step immediately above are superseded by this implementation and test. An all-4-KiB alignment experiment (`build/heap-soak/20261216-155812`) crashed inside XAPI's free-list code at `0x0027D540` on a bad pointer. That experiment also misaligned an explicit 1-MiB `MEM_RESERVE`, so it did not isolate whether the small top-down page requests need 64-KiB bases. It does not show that the top-down request itself is invalid.

The runtime now keeps two guest address frontiers: ordinary guest allocations grow upward, while `NtAllocateVirtualMemory` reservations marked `TOP_DOWN` grow down from guest RAM's upper end. A 4 KiB page bitmap tracks each reserved region's commit state; decommit leaves its address reservation intact, release returns it, and newly committed pages are zeroed unless `NOZERO` is set. VM reservations retain 64 KiB allocation granularity, which avoided the XAPI free-list failure. The runtime startup allocator self-test checks downward placement, free/reuse, and `NOZERO` preservation.

Validation:

- One-race run `build/heap-soak/20261216-155934`: race reached `CRaceResultsWindow`; no XAPI free-list fault or heap exhaustion.
- Three-race run `build/heap-soak/20261216-160254`: all 3 races reached `CRaceResultsWindow`; no `guest heap exhausted` event. The final result snapshot reports `top=0x04560000`, `tail=0x01BD0000`, and about `0x01E1A000` bytes free across 541 ranges. The largest reusable free range was `0x1F000`; the top-down VM arena is allocated down from the high end, separate from the bottom-up heap. This confirms the high-end placement is separated from the low-end guest heap, not that every XAPI allocation pattern can no longer exhaust memory.
- After the soak, `python tools/build.py --runtime` rebuilt the current source successfully (`built build\\redline.exe`). I then launched that binary minimized for an 8-second startup smoke check. It stayed alive, logged normal VM reservations and audio initialization, and did not report `guest_alloc self-test failed`; the allocator self-test therefore passed. The full 3-race soak was on the immediately preceding build, before adding that startup self-test; its VM placement/lifecycle logic is the same. The final rebuilt executable has not yet been rerun through a full soak.

The chosen 64 KiB reservation granularity is supported by this observed XAPI behavior, while the page bitmap retains 4 KiB commit granularity. This is an empirical compatibility choice; the Xenia source is a useful XDK cross-reference, not definitive documentation for this original Xbox title. A three-race soak is a regression check, not proof against rare heap exhaustion. In particular, it did not reproduce the original 4.7 MiB allocation failure, so longer multi-track testing remains useful.

## Reusable-range placement experiment (2026-12-16)

The ordered free list already merges adjacent ranges on release. The normal bottom-up allocator previously used first-fit, so small allocations could consume the start of an early large hole even when a tighter hole existed later. It now chooses the smallest suitable reusable range; top-down VM allocations still choose the highest-address suitable range to preserve `TOP_DOWN` behavior. The startup allocator self-test still passes.

One-race run with this policy: `build/heap-soak/20261216-161702/build/redline.log`. It reached `CRaceResultsWindow` without heap exhaustion. Against the previous one-race run (`20261216-155934`, same soak settings), the result snapshot had 528 instead of 537 reusable ranges, 824 instead of 828 live blocks, and `0x4000` fewer live bytes. The largest reusable free range remained `0x2F000` (188 KiB), so the change reduced the number of fragments modestly but did not make the largest hole bigger. The contiguous unallocated gap between the two allocator frontiers was `0x244F000` (~36.3 MiB), compared with `0x23FF000` (~36.0 MiB) in the earlier run. Run-to-run state can affect these values; this single comparison is suggestive, not conclusive.

This placement policy is a small improvement, not a complete fragmentation fix. Live guest allocations cannot be compacted safely because the game holds raw pointers. The next useful investigation is to histogram reusable range sizes and identify which live blocks pin the largest gaps over several identical cycles; any stronger change should be guided by those lifetimes rather than by moving guest memory.

## Free-range histogram and dominant fragment pattern (2026-12-16)

Parsed the final full heap maps for `20261216-155934`, `20261216-160254`, and the best-fit run `20261216-161702`:

- In the best-fit run, 509 of 528 reusable ranges are exactly `0xF000` (60 KiB); 18 are under 4 KiB, and only one other range is between 64 KiB and 1 MiB. The total reusable-range bytes are about 29.6 MiB, mostly represented by those 60-KiB gaps.
- Those `0xF000` gaps are consistently bracketed by live `0x1000` (`4 KiB`) blocks tagged `virtual`, caller `0x00267332` (Forza's XAPI VM wrapper). The same pattern appears in both older 64-KiB-granularity runs. This is the source of the apparent fragmentation: one 4-KiB XAPI region at a 64-KiB address interval leaves 60 KiB between it and the next possible 64-KiB-aligned base.
- These extents remain available to ordinary low-alignment allocations, but cannot host another 64-KiB-aligned VM base, and are far too small for the 4.7-MiB request. The final best-fit snapshot still had a contiguous `0x244F000` (~36.3 MiB) gap between the bottom-up and top-down frontiers, so the large request could fit at that point.
- If future live XAPI 4-KiB reservations keep consuming one 64-KiB slot each and are not released, about 500 more such slots would reduce that 36.3-MiB gap below 4.7 MiB. This is a rough capacity estimate; releases, larger reservations, non-VM allocations, and different video-mode RAM limits change it.

The 4-KiB-alignment experiment returned consecutive page-aligned addresses from the top of RAM, then later crashed inside XAPI's list insertion (`0x0027D540`) with a list pointer outside the configured guest RAM. The trace does not establish whether XAPI requires 64-KiB bases or whether another VM/list invariant was violated, so removing that alignment is not yet a safe fix. The actionable conclusion is that current fragmentation is predominantly XAPI's address-granularity padding, not the normal allocator's first-fit behavior. Best-fit reduces the number of unrelated free extents slightly, but cannot remove the 60-KiB VM padding pattern.

## Three-race best-fit lifecycle check (2026-12-16)

Run: `build/heap-soak/20261216-162805/build/redline.log`; all three races completed.

- The 4-KiB `virtual` block count at result screens was 510, 511, then 510. Comparing addresses, race 2 retained 506, added 5, and released 4 relative to race 1; race 3 retained 507, added 3, and released 4 relative to race 2. That is roughly stable churn, not a rising per-race population of 4-KiB XAPI reservations.
- The number of free ranges was 528, 530, 530; the largest free range was `0x2F000`, `0x2A000`, `0x1F000`. The `0xF000` alignment gaps remained dominant at every result screen (509, 512, 511 ranges in the 4-64-KiB band). Best-fit therefore has not removed the XAPI padding pattern.
- The 4.7-MiB request still had room in the contiguous frontier gap at the final results screen (`0x1C40000`, about 28.25 MiB). The test did not invoke that exact request, so this is capacity evidence from the snapshot, not direct proof of success.

This makes a persistent leak of the 4-KiB XAPI reservations less likely across these three race transitions. The remaining large-hole fragmentation is primarily an address-granularity/layout cost. Next, inspect the XAPI allocator's expectation around 64-KiB reservation bases and why the 4-KiB-base experiment corrupted its list before attempting another granularity change.

## Split reserve/commit alignment probe (2026-12-16)

Static review found a flaw in the earlier all-4-KiB experiment (`20261216-155812`): it also gave an explicit 1-MiB `MEM_RESERVE` request (`type=0x2000`, caller `0x002F8EC0`) the unaligned base `0x00871000`. The stable build instead returns `0x00880000`. That violates the usual 64-KiB reservation-base rule and could have caused the first XAPI list corruption; therefore the earlier crash did not isolate the alignment needed by the small page requests.

I tested a split policy: keep 64-KiB alignment when `MEM_RESERVE` is set (or large pages are requested), and use page alignment for commit-only XAPI requests. It returned contiguous 4-KiB bases for `0x901000` requests, and the original large `0x4B8000` XAPI request succeeded at `0x03BD0000` and was released. The run nevertheless exited before any race: XAPI later faulted in `0x0026AEF8` at `mov eax,[esi+0x18]` with `ESI=0`, while unwinding/releasing VM-backed memory. This is a different failure from the earlier invalid freelist pointer. The trace does not identify why XAPI passed or retained a null structure pointer, so page-aligned commit-only regions are not yet safe.

I restored the known-good 64-KiB allocation-granularity policy and rebuilt the runtime. The split policy remains only a diagnostic result, not the current source behavior. The next static target is the object passed into `0x0026AEF8` and the allocation/free path that leaves it null; do not conclude that 64-KiB alignment itself is required until that path is understood.

## XAPI null-descriptor trace (2026-12-16)

I instrumented the split-alignment probe immediately before `0x0026BDA5` calls `0x0026AEF8`. The failing record was:

`manager=0x00880000 record=0x07F4E6F8 class=0x1C descriptor=0 ptr=0x07FE0008 remain=0x91000 size=0x91F8 page=0x90`

The generated code shows the chain: `0x0026CD00` calls `0x0026BDA5`; that routine reads the record's class byte at `[record+4]`, then looks up `manager + 0x60 + class*4`. For class `0x1C`, this is address `0x008800D0`, whose value was zero. It passes that zero to `0x0026AEF8`, which immediately reads `[arg+0x18]` and faults. The null is therefore already present in XAPI's own class-descriptor table before the helper call; the host `NtFreeVirtualMemory` implementation is not the instruction dereferencing it.

The split probe had correctly aligned the initial 1-MiB `MEM_RESERVE` at `0x00880000`. Small `0x901000` allocations used consecutive 4-KiB bases, and the original `0x4B8000` request succeeded and was released. The later failure occurred while XAPI processed a record tagged class `0x1C`, with the table entry for that class absent. This strongly suggests 4-KiB commit-only reservations violate an implicit XAPI region/class bookkeeping assumption (or expose a missing class-registration path); it is more specific than the earlier generic “bad list pointer” diagnosis, but does not yet prove the exact alignment rule.

The trace-only `VMTEST_4K` override and null-descriptor print were removed after capture. The checked-in runtime policy remains 64-KiB alignment for these VM bases. Next investigation: find every writer/clearer of `manager[class]` in the generated code and determine why class `0x1C` was never registered or was cleared before this decommit.

A follow-up trace logged class registration as well as the failing lookup. At the fault, the record's owner field (`record+0x18`) was `0x0087A9B4`, while the lookup manager was `0x00880000`; `manager[0x1C]` remained null. No class-`0x1C` registration event appeared before the fault. Static cross-reference found the table writes only in `0x0026BB00` (two branches of the same constructor/registration routine); I found no corresponding table-clear instruction in this code unit. Thus the record carries class `0x1C` without a registered descriptor in the manager being used for this cleanup. The mismatch may be a wrong-owner/cross-region bookkeeping path or a copied/stale class tag; the evidence is not enough to decide which.


## Soak runner controls (2026-12-16)

Automated runs now set `NO_CONTROLLER=1`, so SDL does not enumerate/open controllers or send rumble; this avoids taking controller access during AutoDrive tests. They set `MUTE=1` to keep the mixer/timing active while zeroing host audio output, and `TESTMINIMIZED=1` to show the test window minimized without activation. `-ManualDrive` omits `NO_CONTROLLER` and `TESTMINIMIZED` so the user can use a controller and see the game, while keeping audio muted. The updated build completed successfully; the next test can verify the runtime log lines and minimized window state.

Owner-table comparison from run `20261216-172834` resolved the immediate null: the failed lookup was performed through manager `0x00880000`, where class `0x1C` is null, while the record’s owner `0x0087A9B4` has `owner[0x1C] = 0x28`. This is direct evidence that the descriptor exists under a different owner. The deallocation path is using a manager that does not own this record (or the record was routed to the wrong manager), so this is not simply a missing global class registration. Next static step: trace who supplies EBX to `0x0026BDA5` from `0x0026CD00`, then compare that manager selection with `record+0x18` and determine whether cross-manager records are valid.

The temporary `VMTEST_4K` override and diagnostic print have been removed from source. The experimental log and copied test binary remain in the dated soak directory for evidence; production source continues with 64-KiB reservation alignment.

Static follow-through: `0x0026C473` initializes its saved manager from its first argument (`EBX = [EBP+8]`) and later its cleanup loop invokes `0x0026BDA5` with that saved manager plus a record from the loop. `0x0026BDA5` deliberately indexes the passed manager's class table; it does not use `record+0x18` for the lookup. In the failing test, the record’s owner points to a different object which does have the class descriptor, but the record was still encountered in the list being drained by the `0x00880000` manager. That indicates an inconsistent list/owner relationship exposed by the experimental 4-KiB commit-only layout. It does not by itself prove a production XAPI bug under the standard 64-KiB policy; the experimental policy is already known to crash before a race and must remain disabled.

Correction after a focused reprobe (`20261216-173435`): I previously treated `owner[0x1C] = 0x28` as evidence that the descriptor existed under the owner. That was too strong: `0x28` is not a valid guest pointer, and the probe observed no class-`0x1C` registration at the write site in `0x0026BBF5`. The run fails deterministically before any race, at `0x0026AEF8` reading address `0x18` with `ESI=0`, after `0x0026BDA5` selects a null descriptor from manager `0x00880000` for record `0x07F4E6F8` (class `0x1C`, recorded owner `0x0087A9B4`). The owner-table value is therefore likely stale/corrupt or simply not a descriptor; it cannot establish a valid alternate owner.

Static code confirms `0x0026BB00` normally writes the descriptor pointer into the table at `[manager + class*4 + 0x60]` and stores that manager in record `+0x18`. Since no class-`0x1C` registration ran in this process, the failing record is stale/corrupt or its class byte/list membership was corrupted. The current evidence does not distinguish those cases, and the failing behavior remains specific to the unsafe 4-KiB alignment experiment. Temporary probe code has been removed; restore the normal 64-KiB reservation alignment before any further use.

## Write-watch follow-up (`20261216-174046` / `20261216-174426`)

The built-in `MEMWATCH=r07F4E6FC` watchpoint was armed after startup. `0x07F4E6FC` is the dword at `record 0x07F4E6F8 + 4` that the failing XAPI path later reads as the class tag. The watch observed two guest writes:

- `0x00282A1C`: `mov [eax+0x1C], ebx`, writing `0x00892190` to the watched dword.
- `0x0002FDB3`: `mov [edx+eax*4], ecx`, writing `0x07F5921C` to that same dword. This is in `f_0002FD70`, which reallocates/copies a 32-bit dynamic array. The low byte of the copied pointer (`0x1C`) becomes the class value later consumed by `0x0026BDA5`.

This identifies a concrete overwrite preceding the null-descriptor crash: an array-copy destination overlaps the XAPI record's class field, replacing it with pointer data. It is not evidence that XAPI intentionally assigned class `0x1C`. The runtime heap dump logs the containing `0x07F4E000..0x07F4F000` page as a 4-KiB `virtual` reservation. The immediate remaining question is why the vector's destination lands inside the record in this 4-KiB test layout: either the array's backing pointer/range was already corrupted, or the XAPI allocator reused overlapping storage. The current log does not include the guest values for the vector base/index at that store (the host register dump is unrelated to emulated guest registers), so it does not yet distinguish these.

The reproducible run again exited before a race with guest read `0x18` in `0x0026AEF8`. I removed the temporary 4-KiB override and host-register print; only the dated run logs preserve this experiment. Next capture should log emulated `c->edx`, `c->eax`, `c->esi`, source value, and `c->ebx` immediately before guest instruction `0x0002FDB3`, gated on destination `0x07F4E6FC`, then inspect the vector object's size/capacity and buffer allocation record.

Refined interpretation: the watch logs show the first write to the overlapping dword as `0x00282A1C` storing pointer `0x00892190`, then the vector-copy write at `0x0002FDB3` replacing it with pointer `0x07F5921C`. Thus the word at `record+4` is being used as a pointer field by the `0x00282A1C` object setup and later as an array element destination. Its low byte only resembles XAPI class `0x1C` after the second write. This is stronger evidence of overlapping/reused guest storage than of an XAPI class-registration omission. The exact vector instance and why its buffer targets this address still need guest-register logging inside the lifted function; host CPU register values are not the emulated register values.

I restored the normal alignment and rebuilt `redline.exe`. `python tools/build.py --runtime` hit MSVC C1902 twice, so I compiled the two changed runtime translation units without `/Zi` and relinked against the existing runtime objects; this produced the normal runtime executable. No experiment hooks remain in source.

A further one-race split-alignment run (`20261216-174854`) completed normally to `CRaceResultsWindow`; the address-specific vector-copy log did not fire. This confirms the pre-race overlap failure is intermittent/run-state-dependent, despite recurring at the same address in the earlier two diagnostic runs. It also shows why the one-address follow-up cannot by itself prove a deterministic allocator collision. A more general next probe should log vector-copy destinations that land anywhere inside a currently live `virtual` block, or take an on-demand RAM/heap snapshot at first mismatch, rather than pinning the prior address.

## Variable-address vector trace (`20261216-175412`)

The expanded temporary logger captured the same general failure before the crash. `f_0002FD70` copied ten 32-bit entries into a freshly selected destination beginning at `0x07F4E6E0`, with the old source buffer at `0x07F5A590`'s referenced data. Specifically, indices 6 and 7 wrote `0x07F591F8` to `0x07F4E6F8` and `0x07F5921C` to `0x07F4E6FC`. In the earlier failure trace, `0x07F4E6F8` was the record passed to XAPI cleanup and `+4` was interpreted as its class byte. The copied buffer therefore overwrites exactly the record-shaped bytes that later lead to the null-descriptor fault.

The vector growth itself is copying a valid ten-element array; the vector wrapper reports a new backing store of `0x28` bytes. The XAPI list still referencing an interior address in that reused storage is consistent with a stale list node/use-after-free in the 4-KiB experimental layout. We still need the old allocation's free/unlink chronology to prove which lifetime transition left that stale pointer. A separate one-race run completed successfully, so this remains intermittent. This experimental finding does not justify changing the normal 64-KiB policy or patching XAPI yet.

The temporary high-address vector logging and 4-KiB alignment override have been removed again. The diagnostic run is `build/heap-soak/20261216-175412/build/redline.log`.
