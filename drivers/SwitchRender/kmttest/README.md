# SwitchRender KMT test

Run `bash drivers/SwitchRender/kmttest/build-kmttest.sh` from the repository root
in Git Bash or MSYS2. The script builds `build/kmttest/kmttest.exe` with ARM64
llvm-mingw. Set `LM` to override the compiler directory or `OUT` to override the
output directory. Relative overrides are resolved from the script directory.

Copy the executable to the Switch and run it from a normal Windows terminal.
Administrator rights are unnecessary. Use `kmttest.exe -v` for structure sizes
and handles. Use `kmttest.exe -luid 00000000:000012AB` to select an enumerated
adapter by its hexadecimal LUID even when its version escape fails.

The probe checks adapter discovery, device and context creation, and a 64 KiB
allocation. WDDM 2.x and later also test residency, GPU VA mapping, a
null-render submission, and a monitored fence. Fence waits time out after five
seconds. The submission tests the OS path without executing a GPU workload.

On WDDM 1.x (switchrender 0.5.0 and later) it submits three SWR_CMD STORE
records through `D3DKMTRender` and reads the driver state back with escape
'SWRS': the fences must complete and the last value must arrive. From 0.6.0 the
jobs run on the GM20B through switchgpu, and `render_on_gpu` checks that the
GPU wrote the fence id and the value; from 0.6.2 it first waits (up to 15 s)
for the GPU to wake (`gpu_ready`). `kmttest.exe -tdr` adds a job that never
completes so Windows resets the adapter (TDR). That blue-screens with 0.5.0 to
0.6.2 (VIDEO_MEMORY_MANAGEMENT_INTERNAL after ResetFromTimeout): do not use it.

Each attempted step reports PASS or an NTSTATUS. SKIP lines are excluded from
the totals. The process exits with 0 if all attempted steps pass, 1 if a step
fails, or 2 for invalid arguments.
