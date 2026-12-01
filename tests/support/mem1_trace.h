/* Native-only libc lifetime census. No production allocator substitution. */
#ifndef MEM1_TRACE_H
#define MEM1_TRACE_H
void mem1_trace_sample(unsigned chunks);
#endif
