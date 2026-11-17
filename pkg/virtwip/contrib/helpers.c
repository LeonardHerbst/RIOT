// #ifdef FEMTO_CONTAINER_USER_HELPER
#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>

#include "irq.h"
#include "mutex.h"
#include "rmutex.h"
#include "sched.h"
#include "sema.h"
#include "shared.h"
#include "thread.h"
#include "ztimer.h"

#include "net/netif.h"
#include "sock_types.h"
#include "lwip_init_devs.h"
#include "virtwip_glue.h"
#include "virtwip_sync.h"

#include "femtocontainer/femtocontainer.h"
#include "lwip/api.h"
#include "lwip/netif.h"

#define ARG1 (uintptr_t)regs[1]
#define ARG2 (uintptr_t)regs[2]
#define ARG3 (uintptr_t)regs[3]
#define ARG4 (uintptr_t)regs[4]

/* Ztimer Helper */
static uint32_t femtoh_now_ms(f12r_flow_t *flow, uint64_t *regs)
{
    (void)flow;
    (void)regs;
    return ztimer_now(ZTIMER_MSEC);
}

/* Sync objects: the VM passes handles (virtwip_sync.h). A handle that does
 * not resolve (0, forged, freed) or an object freed while in use stops the
 * flow. Upper bits set in the 64-bit register make the handle invalid. */
#define HANDLE  ((regs[1] <= UINT16_MAX) ? (uint32_t)regs[1] : 0)

static uint32_t _abort_flow(f12r_flow_t *flow, const char *what, uint64_t handle,
                            const char *why)
{
    printf("virtwip: %s handle 0x%" PRIx64 " %s\n", what, handle, why);
    flow->flow_flags |= FC_FLOW_ABORT;
    return UINT32_MAX;
}

static uint32_t _free_result(f12r_flow_t *flow, const char *what, uint64_t handle,
                             int res)
{
    if (res == -EINVAL) {
        return _abort_flow(flow, what, handle, "is invalid");
    }
    if (res == -EBUSY) {
        return _abort_flow(flow, what, handle, "freed while in use");
    }
    return 0;
}

/* Mutex Helper */
static uint32_t femtoh_mutex_new(f12r_flow_t *flow, uint64_t *regs)
{
    (void)flow;
    (void)regs;
    return virtwip_mutex_new();
}

static uint32_t femtoh_mutex_free(f12r_flow_t *flow, uint64_t *regs)
{
    return _free_result(flow, "mutex", regs[1], virtwip_mutex_free(HANDLE));
}

static uint32_t femtoh_mutex_lock(f12r_flow_t *flow, uint64_t *regs)
{
    mutex_t *mutex = virtwip_mutex_get(HANDLE);
    if (mutex == NULL) {
        return _abort_flow(flow, "mutex", regs[1], "is invalid");
    }
    mutex_lock(mutex);
    return 0;
}

static uint32_t femtoh_mutex_unlock(f12r_flow_t *flow, uint64_t *regs)
{
    mutex_t *mutex = virtwip_mutex_get(HANDLE);
    if (mutex == NULL) {
        return _abort_flow(flow, "mutex", regs[1], "is invalid");
    }
    mutex_unlock(mutex);
    return 0;
}

/* Semaphore Helper */
static uint32_t femtoh_sem_new(f12r_flow_t *flow, uint64_t *regs)
{
    (void)flow;
    return virtwip_sem_new((uint8_t)regs[1]);
}

static uint32_t femtoh_sem_free(f12r_flow_t *flow, uint64_t *regs)
{
    return _free_result(flow, "semaphore", regs[1], virtwip_sem_free(HANDLE));
}

static uint32_t femtoh_sem_signal(f12r_flow_t *flow, uint64_t *regs)
{
    sema_t *sem = virtwip_sem_get(HANDLE);
    if (sem == NULL) {
        return _abort_flow(flow, "semaphore", regs[1], "is invalid");
    }
    sema_post(sem);
    return 0;
}

static uint32_t femtoh_sem_wait_ms(f12r_flow_t *flow, uint64_t *regs)
{
    sema_t *sem = virtwip_sem_get(HANDLE);
    unsigned int count = (unsigned int)ARG2;

    if (sem == NULL) {
        return _abort_flow(flow, "semaphore", regs[1], "is invalid");
    }
    if (count != 0) {
        uint32_t start = ztimer_now(ZTIMER_MSEC);
        int res = sema_wait_timed_ztimer(sem, ZTIMER_MSEC, count);
        uint32_t stop = ztimer_now(ZTIMER_MSEC);
        if (res == -ETIMEDOUT) {
            return UINT32_MAX;
        }
        return stop - start;
    }
    else {
        sema_wait(sem);
        return 0;
    }
}

/* Mbox Helper */
static uint32_t femtoh_mbox_new(f12r_flow_t *flow, uint64_t *regs)
{
    (void)flow;
    (void)regs;
    return virtwip_mbox_new();
}

static uint32_t femtoh_mbox_free(f12r_flow_t *flow, uint64_t *regs)
{
    return _free_result(flow, "mbox", regs[1], virtwip_mbox_free(HANDLE));
}

static uint32_t femtoh_mbox_post(f12r_flow_t *flow, uint64_t *regs)
{
    virtwip_mbox_t *mbox = virtwip_mbox_get(HANDLE);
    void *msg = (void *)ARG2;

    if (mbox == NULL) {
        return _abort_flow(flow, "mbox", regs[1], "is invalid");
    }
    msg_t m = { .content = { .ptr = msg }, .type = _MSG_SUCCESS };
    mbox_put(&mbox->mbox, &m);
    return 0;
}

static uint32_t femtoh_mbox_trypost(f12r_flow_t *flow, uint64_t *regs)
{
    virtwip_mbox_t *mbox = virtwip_mbox_get(HANDLE);
    void *msg = (void *)ARG2;

    if (mbox == NULL) {
        return _abort_flow(flow, "mbox", regs[1], "is invalid");
    }
    msg_t m = { .content = { .ptr = msg }, .type = _MSG_SUCCESS };
    return (uint32_t)mbox_try_put(&mbox->mbox, &m);
}

/* The VM's message slot (ARG2) is 8 bytes on every host and must be
 * writable by this flow: checked before waiting, written after */
static bool _msg_slot_ok(f12r_flow_t *flow, uint64_t *regs)
{
    return f12r_check_access(flow, (void *)ARG2, sizeof(bpfptr_t), FC_MEM_REGION_WRITE);
}

static uint32_t femtoh_mbox_fetch(f12r_flow_t *flow, uint64_t *regs)
{
    void *msg;

    if (!_msg_slot_ok(flow, regs)) {
        return _abort_flow(flow, "mbox", regs[1], "fetch into an invalid message slot");
    }
    uint32_t res = virtwip_mbox_fetch(HANDLE, &msg, (uint32_t)ARG3);
    if (res == VIRTWIP_MBOX_INVALID) {
        return _abort_flow(flow, "mbox", regs[1], "is invalid");
    }
    if (res != VIRTWIP_MBOX_TIMEOUT) {
        *(bpfptr_t *)ARG2 = (bpfptr_t)(uintptr_t)msg;
    }
    return res;
}

static uint32_t femtoh_mbox_tryfetch(f12r_flow_t *flow, uint64_t *regs)
{
    virtwip_mbox_t *mbox = virtwip_mbox_get(HANDLE);
    msg_t m;

    if (mbox == NULL) {
        return _abort_flow(flow, "mbox", regs[1], "is invalid");
    }
    if (!_msg_slot_ok(flow, regs)) {
        return _abort_flow(flow, "mbox", regs[1], "fetch into an invalid message slot");
    }
    if (mbox_try_get(&mbox->mbox, &m)) {
        assert(m.type == _MSG_SUCCESS);
        *(bpfptr_t *)ARG2 = (bpfptr_t)(uintptr_t)m.content.ptr;
        return 1;
    }
    return 0;
}

/* SYS_ARCH_PROTECT: one recursive lock for all of lwIP's protected sections
 * (lwIP allows nesting them) */
static rmutex_t _protect = RMUTEX_INIT;

static uint32_t femtoh_protect(f12r_flow_t *flow, uint64_t *regs)
{
    (void)flow;
    (void)regs;
    rmutex_lock(&_protect);
    return 0;
}

static uint32_t femtoh_unprotect(f12r_flow_t *flow, uint64_t *regs)
{
    (void)flow;
    (void)regs;
    rmutex_unlock(&_protect);
    return 0;
}

/* Thread Helper */
/* Support structure for creating new threads */
typedef struct {
    mutex_t sync;
    f12r_flow_t *flow;
    char *bpf_stack;
    int bpf_stack_size;
    char *vm_func;
    void *arg;
} _thread_starter_params_t;

static void *_thread_starter(void *params_ptr)
{
    _thread_starter_params_t *params = params_ptr;
    char *vm_func = params->vm_func;
    void *arg = params->arg;

    f12r_flow_t flow = {
        .f12r = params->flow->f12r,
        .stack = (uint8_t *)params->bpf_stack,
        .stack_size = params->bpf_stack_size,
        .branch_limit = 0,  /* unlimited: the thread (tcpip) loops forever */
    };

    mutex_unlock(&params->sync);

    int64_t result;
    f12r_execute(&flow, arg, sizeof(intptr_t), &result, vm_func);

    return NULL;
}

#ifndef VIRTWIP_NUM_THREADS
/** Threads lwIP may start (sys_thread_new): only the tcpip thread */
#define VIRTWIP_NUM_THREADS     (1)
#endif

#ifndef VIRTWIP_THREAD_STACKSIZE
/** Native stack of such a thread (the tcpip thread): it runs the interpreter
 * and the helpers. nrf52840dk peaked at ~2 KB (vs. 1 KB for upstream lwIP's
 * tcpip thread), so THREAD_STACKSIZE_DEFAULT overflowed on Cortex-M. */
#define VIRTWIP_THREAD_STACKSIZE    (THREAD_STACKSIZE_LARGE + THREAD_EXTRA_STACKSIZE_PRINTF)
#endif

/* Host memory, not taken from the VM: a native stack inside the lwIP heap
 * could be corrupted by the VM, and an overflow corrupts lwIP's objects. */
static char _thread_stacks[VIRTWIP_NUM_THREADS][VIRTWIP_THREAD_STACKSIZE]
    __attribute__((aligned(8)));
static unsigned _threads_used;

static uint32_t femtoh_thread_new(f12r_flow_t *flow, uint64_t *regs)
{
    virtwip_thread_info_t *params = (virtwip_thread_info_t *)ARG1;

    unsigned irq_state = irq_disable();
    unsigned idx = _threads_used;
    if (idx < VIRTWIP_NUM_THREADS) {
        _threads_used++;
    }
    irq_restore(irq_state);
    if (idx >= VIRTWIP_NUM_THREADS) {
        printf("virtwip: no stack for thread %s (VIRTWIP_NUM_THREADS)\n",
               (const char *)(uintptr_t)params->name);
        return (uint32_t)-ENOMEM;
    }

    _thread_starter_params_t thread_params = {
        .sync = MUTEX_INIT_LOCKED,
        .bpf_stack = params->bpf_stack,
        .bpf_stack_size = params->bpf_stack_size,
        .flow = flow,
        .vm_func = params->vm_func,
        .arg = (void *)(intptr_t)params->arg,
    };

    kernel_pid_t res = thread_create(_thread_stacks[idx], sizeof(_thread_stacks[idx]),
                                     params->prio, 0,
                                     &_thread_starter, (void *)&thread_params,
                                     (char *)params->name);
    if (res <= 0) {
        return (uint32_t)res;
    }

    mutex_lock(&thread_params.sync);

    thread_yield_higher();
    return (uint32_t)res;
}

static uint32_t femtoh_thread_getpid(f12r_flow_t *flow, uint64_t *regs)
{
    (void)flow;
    (void)regs;
    return thread_getpid();
}

static uint32_t femtoh_call_netconn_cb(f12r_flow_t *flow, uint64_t *regs)
{
    (void)flow;
    struct netconn *conn = (struct netconn *)ARG1;
    enum netconn_evt evt = (enum netconn_evt)ARG2;
    int len = (int)ARG3;
    netconn_cb(conn, evt, len);
    return 0;
}

static uint32_t femtoh_call_fp_netif_init_fn(f12r_flow_t *flow, uint64_t *regs)
{
    (void)flow;
    netif_init_fn_raw fn = (netif_init_fn_raw)ARG1;
    virtwip_netif_t *netif = (virtwip_netif_t *)ARG2;

    // TODO check against a whitelist to which legal callbacks are added during
    // initialization
    return (uint32_t)fn(netif);
}

static uint32_t femtoh_call_fp_netif_linkoutput_fn(f12r_flow_t *flow, uint64_t *regs)
{
    (void)flow;
    netif_linkoutput_fn_raw fn = (netif_linkoutput_fn_raw)ARG1;
    virtwip_netif_t *netif = (virtwip_netif_t *)ARG2;
    pbuf_t *p = (pbuf_t *)ARG3;

    // TODO check against a whitelist to which legal callbacks are added during
    // initialization
    return (uint32_t)fn(netif, p);
}

#if VIRTWIP_SLIPDEV && LWIP_IPV4
static uint32_t femtoh_call_slip_output4(f12r_flow_t *flow, uint64_t *regs)
{
    (void)flow;
    virtwip_netif_t *netif = (virtwip_netif_t *)ARG1;
    pbuf_t *p = (pbuf_t *)ARG2;
    const ip4_addr_t *addr = (const ip4_addr_t *)ARG3;

    return (uint32_t)slip_output4(netif, p, addr);
}
#endif /* VIRTWIP_SLIPDEV && LWIP_IPV4 */

#if VIRTWIP_SLIPDEV && LWIP_IPV6
static uint32_t femtoh_call_slip_output6(f12r_flow_t *flow, uint64_t *regs)
{
    (void)flow;
    virtwip_netif_t *netif = (virtwip_netif_t *)ARG1;
    pbuf_t *p = (pbuf_t *)ARG2;
    const ip6_addr_t *addr = (const ip6_addr_t *)ARG3;

    return (uint32_t)slip_output6(netif, p, addr);
}
#endif /* VIRTWIP_SLIPDEV && LWIP_IPV6 */

f12r_call_t femto_container_user_helper(uint32_t num)
{
    switch (num) {
    case BPF_FUNC_NOW_MS:
        return &femtoh_now_ms;
    case BPF_FUNC_MUTEX_NEW:
        return &femtoh_mutex_new;
    case BPF_FUNC_MUTEX_FREE:
        return &femtoh_mutex_free;
    case BPF_FUNC_MUTEX_LOCK:
        return &femtoh_mutex_lock;
    case BPF_FUNC_MUTEX_UNLOCK:
        return &femtoh_mutex_unlock;
    case BPF_FUNC_SEM_NEW:
        return &femtoh_sem_new;
    case BPF_FUNC_SEM_FREE:
        return &femtoh_sem_free;
    case BPF_FUNC_SEM_SIGNAL:
        return &femtoh_sem_signal;
    case BPF_FUNC_SEM_WAIT_MS:
        return &femtoh_sem_wait_ms;
    case BPF_FUNC_MBOX_NEW:
        return &femtoh_mbox_new;
    case BPF_FUNC_MBOX_FREE:
        return &femtoh_mbox_free;
    case BPF_FUNC_MBOX_POST:
        return &femtoh_mbox_post;
    case BPF_FUNC_MBOX_TRYPOST:
        return &femtoh_mbox_trypost;
    case BPF_FUNC_MBOX_FETCH:
        return &femtoh_mbox_fetch;
    case BPF_FUNC_MBOX_TRYFETCH:
        return &femtoh_mbox_tryfetch;
    case BPF_FUNC_PROTECT:
        return &femtoh_protect;
    case BPF_FUNC_UNPROTECT:
        return &femtoh_unprotect;
    case BPF_FUNC_THREAD_NEW:
        return &femtoh_thread_new;
    case BPF_FUNC_THREAD_GETPID:
        return &femtoh_thread_getpid;
    case BPF_FUNC_CALL_NETCONN_CB:
        return &femtoh_call_netconn_cb;
#if VIRTWIP_SLIPDEV && LWIP_IPV4
    case BPF_FUNC_CALL_SLIP_OUTPUT4:
        return &femtoh_call_slip_output4;
#endif /* VIRTWIP_SLIPDEV && LWIP_IPV4 */
#if VIRTWIP_SLIPDEV && LWIP_IPV6
    case BPF_FUNC_CALL_SLIP_OUTPUT6:
        return &femtoh_call_slip_output6;
#endif /* VIRTWIP_SLIPDEV && LWIP_IPV6 */
    case BPF_FUNC_CALL_FP_NETIF_INIT_FN:
        return &femtoh_call_fp_netif_init_fn;
    case BPF_FUNC_CALL_FP_NETIF_LINKOUTPUT_FN:
        return &femtoh_call_fp_netif_linkoutput_fn;
    default:
        return NULL;
    }
}
// #endif
