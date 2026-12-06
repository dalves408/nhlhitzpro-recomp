/* PROJECT OVERRIDE (NHL Hitz Pro): the 64-bit Interlocked calls the netplay
 * lockstep code uses, for the Linux build (the toolkit's win32_compat.h has
 * only InterlockedCompareExchange64). Windows has them already. */
#ifndef NHL_ATOMIC64_H
#define NHL_ATOMIC64_H
#ifndef _WIN32
#include <stdint.h>
static inline int64_t nhl_ia64(volatile int64_t *p, int64_t v) { return __atomic_add_fetch(p, v, __ATOMIC_SEQ_CST); }
static inline int64_t nhl_iea64(volatile int64_t *p, int64_t v) { return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST); }
static inline int64_t nhl_ix64(volatile int64_t *p, int64_t v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
#define InterlockedAdd64(p, v)          nhl_ia64((volatile int64_t *)(p), (int64_t)(v))
#define InterlockedExchangeAdd64(p, v)  nhl_iea64((volatile int64_t *)(p), (int64_t)(v))
#define InterlockedExchange64(p, v)     nhl_ix64((volatile int64_t *)(p), (int64_t)(v))
#define InterlockedIncrement64(p)       nhl_ia64((volatile int64_t *)(p), 1)
#endif
#endif
