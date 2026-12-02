// Leak detection is off for every fuzz/standalone binary (SPEC §6.2 item 15): OpenSCAD keeps
// global singletons (caches, builtins) alive for the process lifetime by design.
extern "C" int __lsan_is_turned_off() { return 1; }
