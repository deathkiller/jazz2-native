/*
	Where the data of the Nintendo 64 executable starts in the data cache. libdragon's n64.ld stays the linker script,
	this only adds to it (`INSERT`) and has to be passed before it, see the Nintendo 64 arm of ncine_extra_sources.cmake.

	The VR4300's data cache is 8 KB and direct-mapped: two variables 8 KB apart (or any multiple of it) share a cache
	line and evict each other. n64.ld lays the sections out back to back, so a change of the size of the code moved all
	the data of the program - every static of the engine and of libdragon, and the heap after them - to other lines of
	the cache. Nothing else changed, yet the frames got up to 1.4 ms slower on average: 116 KB more code moved the data
	by 1696 bytes in the cache, which alone cost the actor update 0.33 ms per frame, and the hot statics of the RDP
	dispatch lost the lines the stack placement of RdpDevice::Dispatch() had been measured against.

	So the two runs of data are started at fixed offsets in the cache instead: the initialized data (.data, followed by
	.sdata and the literals) and the zero-initialized data (.sbss, followed by .bss and the heap). The code and the
	read-only data no longer move them; a static added in front of a hot one still does. Each costs at most 8 KB of RAM
	in padding, the first also as much of the ROM (zeros, compressed with the rest).

	The offsets were measured (2026-12-10, perf survey in ares, emulated time): .data at 8 offsets 1 KB apart, then
	.sbss at 13, on 8 levels, where the mean CPU time of a frame spanned 2 ms; then the best ones on all 44 levels.
	Against the layout the build had without this script (.data at 6480, .sbss at 7488) they take 1.4 ms (5%) off the
	mean CPU time, nearly all of it in the RDP dispatch, and 23 fewer of the 396 test stages run below 30 fps. Measure
	again when the data changes a lot - with a harness that keeps its own data out of the way (it moves the data too).
	That was done on 2026-12-28, after the state of the RDP dispatch was gathered in .sbss: .data stayed where it was,
	.sbss moved from 7008 to 4096, which takes 2% off the mean CPU time (the offsets 1 KB around it cost up to 0.7% more).

	Both offsets have to stay multiples of 8 (the alignment n64.ld gives both sections). The padding before .sbss lies
	in the small data that _gp addresses (64 KB from the start of .sdata), which stays far from that limit: .sdata is
	~25 KB, .sbss ~2 KB.
*/

/* Offsets in the 8 KB cache where .data and .sbss start */
N64_DATA_CACHE_OFFSET = 1344;
N64_BSS_CACHE_OFFSET = 4096;

SECTIONS
{
	. = . + ((N64_DATA_CACHE_OFFSET - .) & 0x1FFF);
}
INSERT BEFORE .data;

SECTIONS
{
	. = . + ((N64_BSS_CACHE_OFFSET - .) & 0x1FFF);
}
INSERT BEFORE .sbss;
