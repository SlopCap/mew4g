/*
 * mew4g: musl TCB installation on threads created by the host libc.
 *
 * The static runtime is a musl program that also calls into the host's
 * glibc-linked SDL.  Every thread therefore has two thread pointers: glibc's
 * (created by pthread_create in the host) and musl's (needed by the runtime
 * itself).  i386 gives a thread three GDT TLS slots, so a thread created by
 * the host can carry a glibc TCB, a musl TCB and a Windows TEB at the same
 * time; the runtime switches %gs between the first two at the libc boundary.
 *
 * musl's own pthread_create path cannot be reused for those threads: it calls
 * clone(), registers the thread in musl's thread list and installs a
 * clear_child_tid address.  Overwriting glibc's clear_child_tid would break
 * the host's pthread_join.  These helpers only build the TCB and switch %gs.
 *
 * The pre-switch part must not touch thread-local storage, so allocation uses
 * a pool reserved by the main thread and no errno-setting call is made.
 */
#define SYSCALL_NO_TLS 1
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include "pthread_impl.h"
#include "libc.h"

#define MEW4G_TLS_POOL_BLOCKS 1024

static unsigned char *tls_pool;
static size_t tls_block_size;
static size_t tls_stride;
static unsigned char tls_slots[MEW4G_TLS_POOL_BLOCKS];
static uintptr_t tls_canary;

struct mew4g_user_desc {
	unsigned entry_number;
	unsigned base_addr;
	unsigned limit;
	unsigned seg_32bit : 1;
	unsigned contents : 2;
	unsigned read_exec_only : 1;
	unsigned limit_in_pages : 1;
	unsigned seg_not_present : 1;
	unsigned useable : 1;
	unsigned lm : 1;
};

static int raw_modify_ldt(int func, void *ptr, unsigned long count)
{
	int r;
	__asm__ __volatile__ ("int $0x80"
		: "=a"(r)
		: "a"(123), "b"(func), "c"(ptr), "d"(count)
		: "memory");
	return r;
}

/* The kernel hands out GDT TLS entries first come, first served; glibc may
 * already own the entry the kernel would give us, and overwriting its
 * descriptor breaks the host libc's TLS. Musl TCBs therefore get their own
 * LDT range (2048..4095; the Windows TEB uses 1..2047 and host TCB
 * descriptors, if ever needed, start at 4096). */
#define MEW4G_LDT_TP_FIRST 2048
#define MEW4G_LDT_TP_LAST  4095

static unsigned short install_tp_ldt(void *tp, unsigned slot)
{
	unsigned index = MEW4G_LDT_TP_FIRST + slot;
	if (index > MEW4G_LDT_TP_LAST)
		return 0;

	struct mew4g_user_desc desc;
	unsigned char *p = (unsigned char *)&desc;
	for (unsigned i = 0; i < sizeof desc; i++) p[i] = 0;
	desc.entry_number = index;
	desc.base_addr = (unsigned)(unsigned long)tp;
	desc.limit = 0xfffff;
	desc.seg_32bit = 1;
	desc.contents = 0;
	desc.read_exec_only = 0;
	desc.limit_in_pages = 1;
	desc.seg_not_present = 0;
	desc.useable = 1;

	if (raw_modify_ldt(1, &desc, sizeof desc) < 0)
		return 0;

	unsigned short sel = (unsigned short)((index << 3) | 7);
	__asm__ __volatile__ ("movw %0,%%gs" : : "r"(sel));
	return sel;
}

static int raw_gettid(void)
{
	int r;
	__asm__ __volatile__ ("int $0x80" : "=a"(r) : "0"(224) : "memory");
	return r;
}

/* Canary of the calling thread; read once on the main thread. */
uintptr_t __mew4g_tls_canary(void)
{
	return __pthread_self()->canary;
}

/* Reserve the per-thread TCB pool. Must run on a thread that already has a
 * musl TCB (the process main thread at startup). */
int __mew4g_tls_pool_init(void)
{
	size_t block, total;
	void *p;

	if (tls_pool)
		return 0;
	tls_canary = __pthread_self()->canary;
	block = (libc.tls_size + 4095) & ~(size_t)4095;
	if (block < 4096)
		block = 4096;
	tls_stride = block + sizeof(void *) * PTHREAD_KEYS_MAX;
	total = tls_stride * MEW4G_TLS_POOL_BLOCKS;
	p = mmap(0, total, PROT_READ | PROT_WRITE,
		 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p == MAP_FAILED)
		return -1;
	tls_pool = p;
	tls_block_size = block;
	return 0;
}

/* Build a TCB for the calling thread, copy the static TLS image into it and
 * point %gs at it.  Returns the new selector, or 0 on failure.  On success
 * the caller is running on musl TLS. */
unsigned short __mew4g_tls_install(void)
{
	struct pthread *td;
	unsigned short sel;
	unsigned slot;
	unsigned char *block;

	if (!tls_pool) return 0;
	for (slot = 0; slot < MEW4G_TLS_POOL_BLOCKS; ++slot) {
		unsigned char expected = 0;
		if (__atomic_compare_exchange_n(&tls_slots[slot], &expected, 1, 0,
			__ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
	}
	if (slot == MEW4G_TLS_POOL_BLOCKS) return 0;
	block = tls_pool + slot * tls_stride;
	memset(block, 0, tls_stride);
	td = __copy_tls(block);
	/* pthread_setspecific indexes this array without checking it. */
	td->tsd = (void **)(block + tls_block_size);
	td->self = td;
	sel = install_tp_ldt(td, slot);
	if (!sel) {
		__atomic_store_n(&tls_slots[slot], 0, __ATOMIC_RELEASE);
		return 0;
	}

	/* musl's fast paths (malloc, stdio, thread list) assume a single thread
	 * while this is zero; without musl's pthread_create nothing increments
	 * it, and concurrent malloc would corrupt the heap. */
	__atomic_store_n(&libc.need_locks, 1, __ATOMIC_RELEASE);
	__atomic_fetch_add(&libc.threads_minus_1, 1, __ATOMIC_RELAXED);

	/* Unlike __init_tp: no set_tid_address (glibc owns it), no thread list
	 * registration (we never join through musl). */
	td->detach_state = DT_DETACHED;
	td->tid = raw_gettid();
	td->canary = tls_canary;
	td->locale = &libc.global_locale;
	td->robust_list.head = &td->robust_list.head;
	td->sysinfo = __sysinfo;
	td->next = td->prev = td;

	return sel;
}

/* Call only after switching off the TCB and after all runtime destructors. */
void __mew4g_tls_release(unsigned short sel)
{
	unsigned index = sel >> 3;
	if ((sel & 7) != 7 || index < MEW4G_LDT_TP_FIRST ||
	    index >= MEW4G_LDT_TP_FIRST + MEW4G_TLS_POOL_BLOCKS) return;
	__atomic_store_n(&tls_slots[index - MEW4G_LDT_TP_FIRST], 0, __ATOMIC_RELEASE);
}
