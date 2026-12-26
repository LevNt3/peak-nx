# Unity 6000.3.15f1 Android arm64 internals

Static analysis of the stock IL2CPP Release player. All addresses are hexadecimal
module RVAs. Use the load bias of libunity unless explicitly marked libmain.
[unity_offsets.h](../source/unity_offsets.h) gives the per-method and per-site
evidence. Regenerate from the workspace root with Python 3 and GNU nm.

```sh
a=scratch/recomp/android/Variations/il2cpp/Release
python3 switch-loader/tools/find_offsets.py \
  "$a/Libs/arm64-v8a/libunity.so" "$a/Symbols/arm64-v8a/libunity.sym.so"
```

The stripped, sym and dbg files share GNU ID
`8250bf43181fe0de738d4579c578a0ef61fe736d` and .text RVA 6e8480,
size 13b1fb0. **UNCONFIRMED** byte equality against either sidecar.
Both declare SHT_NOBITS for .text. The stripped .text SHA-256 is
`5acbe64c48f0b65fa4df8d72c2be1d8084998e3801f2662ba3102589da438436`.
The generator pins the complete stripped and sym files, checks expected words
and compares code bytes when a supplied debug file contains them.

## 1. JNI

JNI_OnLoad ac3188 (d10083ff) calls three player registrars at ac31e0,
ac31e8 and ac31f0. Their tables contain 12 UnityPlayer, 20 ActivityOrService
and 2 GameActivity rows. Both orientation rows use ac2fcc. Use the ActivityOrService
table for nativeRender ac2458. The low-memory alias requires the integer
argument of nativeMemoryUsageChanged. There is no separate nativeLowMemory row.

The header groups all 72 rows of 16 tables by ELF object, in registration-table
order. Each 24-byte JNINativeMethod uses three R_AARCH64_RELATIVE addends
for name, signature and symbolized code. Comments include the first word.
Other tables cover ARCore, orientation lock, asset packs, HFP, Camera2,
volume, soft input, accessibility, Java proxies, three Insights helpers and
FMODAudioDevice. Presence does not imply registration during JNI_OnLoad.
NativeLoader belongs to **libmain**. The generator includes its load and
unload rows from sNativeMethods d150 when the sibling binary and sym exist.

## 2. Frame time

TimeManager::Update(double) at 8e4154 increments m_FrameCount (int64 at
+160) and m_RenderFrameCount (int at +168). The reference's pause alias
at +1a8 is **m_SetTimeManually** per DWARF DIE f88d5e. The pair 3400004a,
d65f03c0 returns when set. Body 8e4178 (d10243ff) takes this in x0 and seconds
in d0. SetPause writes m_FirstFrameAfterPause at +159 (39056408).
Do not conflate these flags.

nativeRender calls UnityPlayerLoop at ac24ac (97fffb09). At ac1394 it calls
AndroidVSync::UpdateTimeManager, which branches to ExecuteTimeUpdate.
The TimeUpdateWaitForLastPresentationAndUpdateTime registrator's Forward
at 9128c8 calls the graphics device at vtable +6a0 (91293c, d63f0100)
when rendering and presenting outside batch mode. Otherwise 912944 calls
GetTimeSinceStartup. XR can override the result. The tail dispatch at
912988 (d61f0020) uses vtable +c0, matching TimeManager's relocation at
1ab9bc8 to 8e4154.

GLES goes through AndroidVSync::WaitForLastPresentationAndGetTimestamp,
Android Vulkan calls the Impl directly. Impl a8ed80 samples Swappy target
rate, effective render rate, display rate and on-demand interval. It uses
GetVSyncInfo at a8ee88, can extrapolate from the last two timestamps and
calls WaitVSync at a8eee0 (94007d66) when behind. Active Swappy can bound
or skip the wait. VR and skipped frames have separate paths. No distinct
AndroidFrameTiming symbol was found. **No automatic plain-clock fallback
on missing callbacks was found on the normal presentation path.** A working
frame source should allow the original Update to run. A time hook alone
cannot unblock the earlier wait. On-device behavior is **UNCONFIRMED**.

## 3. Frame source and waits

UnityPlayerLoop can call UnityPause at ac11d0. Its enable path calls
EnableFrameTimeTracker at ac15c8, which selects ChoreographerBase::Get,
seeds both timestamps from clock_gettime(1) and computes s_NanoTimeOffset.
Context 0 uses Java. Context 1 uses NDK above API 23 and Java otherwise
(aae6ac, 71005c1f). Java DoFrame and NDK DoFrame64/DoFrame call
SetFrameTimeNanos(long) at ab510c, ab5868 and ab58c0.

Prefer delivering one monotonic nanosecond timestamp per display tick.
SetFrameTimeNanos aae4d8 locks s_VsyncMonitor 1ba6c84, shifts the timestamps,
increments s_FrameCounter 1ba6ce0, unlocks and broadcasts (aae52c, 143fb20d).
A counter bump alone leaves stale time and sleeping waiters. AndroidVSync's
s_LastVsyncCounter 1ba16c0 is the consumer's target history.

| Site | Stock → diagnostic replacement | Meaning |
|---|---|---|
| WaitVSync(long) aae4a4 | 540000aa → 14000005 | Always take unlock at aae4b8. The normal loop reloads the counter at aae49c after pthread_cond_wait. |
| ChoreographerJava constructor ab4e04 | 17fffff9 → 14000001 | Reference equivalent. Exit to ab4e08 after one wait on the +e8 readiness predicate. A blocking first wait still needs a wakeup. |

The Java constructor runs during initialization. Two separate NDK readiness
loops branch back at abb744 (NdkLooper::WaitForCreation, +88) and ab55e0
(ChoreographerNDK constructor, +178), both 17fffffb. Skipping these can
leave null objects. Implement thread-local looper creation, pipe readiness,
polling, wakeup and one-shot callbacks that can repost themselves.
LooperImpl calls prepare at abb3c4 and pollOnce at abb414. CreateHandler
registers its pipe at abb7c4. HandleMessage obtains the Choreographer at
ab57c8 and posts at ab5810 or ab5834.

All matching names occur only in .dynstr and are ELF imports. No dlsym
lookups found for these names. Supply ALooper_prepare, ALooper_forThread,
ALooper_acquire, ALooper_release, ALooper_addFd, ALooper_removeFd,
ALooper_pollOnce, ALooper_wake, AChoreographer_getInstance and
AChoreographer_postFrameCallback. AChoreographer_postFrameCallback64 is weak.

## 4. Region granularity

The header lists all 21 stock and replacement words. Validate all before
changing any. The 36-bit column uses 32 MiB and the 39-bit column 128 MiB.
Baselib_Memory_AllocatePagesEx computes (pages + alignmentPages − 1) ×
pageSize at 15d87d4/15d8830 and calls mmap at 15d88c0. One 256 MiB region
therefore temporarily needs 512 MiB minus one page of address space.
This is separate from physical RAM consumption.

| Function in the header | Sites | Role |
|---|---:|---|
| LocalLowLevelAllocator::ReserveMemoryBlock | 2 | Round up |
| TLSAllocator::ThreadInitialize | 1 | Clamp size |
| BucketAllocator and DynamicHeapAllocator constructors | 1 each | Region size |
| DynamicHeapAllocator::RequestLargeAllocMemory | 2 | Round up |
| VirtualAllocator::MarkMemoryBlocks | 2 | First and end indices |
| VirtualAllocator::ReserveMemoryBlock | 1 | Alignment in pages |
| VirtualAllocator::GetMemoryBlockFromPointer | 7 | Index, base mask, 255-region backtracking and final subtraction |
| VirtualAllocator::GetBlockInfoFromPointer and MemoryManager::GetAllocatorContainingPtr | 2 each | Upper and lower indices |

VirtualAllocator initializes its directory at construction and frees leaves
in its destructor (106d2a4, f8756a60). SetMemoryBlockOwnerAndOffset reads
the leaf pointer at +60 (106d32c, f8460ea8), allocates a missing leaf and
writes one of 4096 four-byte entries. It receives an already shifted index.
Its split at bit 12 stays fixed. The last three readers in the table are
the direct address lookups, including the inlined lookup at manager +2150.
MarkMemoryBlocks calls the writer at 106d3f0. ReleaseMemoryBlock reuses it
through MarkMemoryBlocks.

The generator scans all code for the two UBFX forms and untagged region
mask. The six matches are confined to MarkMemoryBlocks and the three readers.
A separate sweep of shifts 28/40, size constants and alignment masks in
allocator symbols found the sites above. The two extra sites versus the
reference are LSR #40 at 106d72c and 106f170. For shift S the directory
index starts at S+12, hence 37 or 39. In the corresponding address spaces
these upper indices remain zero even with the original shifts. Including
both keeps the formula consistent. LLVM decoded all 42 replacements.
**UNCONFIRMED** runtime correctness and absence of differently encoded
indirect uses beyond this static audit.

## 5. Thread suspension and signals

BeginLivenessChecking at 8f854c (94049a0c) and EndLivenessChecking at
8f85e4 (940499ea) call scripting_gc_stop_world and scripting_gc_start_world.
The wrappers at a1ed7c/a1ed8c tail-call il2cpp_stop_gc_world and
il2cpp_start_gc_world via slots 1b9fbd8/1b9fbe0 (d61f0000). Implementations
and GC signals inside libil2cpp are **UNCONFIRMED** here.

No tkill, tgkill or pthread_kill imports, matching strings or raw SVC
instructions found. Direct syscall calls use numbers 98, 122, 123, 178
and 270. ChainedSignalHandlers::Install iterates the eight integers at
2cce10 (4, 5, 6, 7, 8, 11, 13, 16) and calls sigaction at a9bb0c.
ForceCrash raises 11 at 9fb388, debug logging raises 5 at 139d924 and
network ping cleanup calls kill with 9 at b52140. None identifies a
Unity-side GC suspension signal.
