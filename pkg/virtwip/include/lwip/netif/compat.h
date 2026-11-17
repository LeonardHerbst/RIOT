/*
 * SPDX-FileCopyrightText: 2021 Google LLC
 * SPDX-License-Identifier: LGPL-2.1-only
 */

#pragma once

/**
 * @ingroup     pkg_lwip
 *
 * @{
 *
 * @file
 * @brief   lwIP definition based on common netif_t struct for network
 *          stack-independent API.
 *
 * @author  Erik Ekman <eekman@google.com>
 */

#include "bhp/event.h"
#include "event.h"
#include "mutex.h"
#include "rmutex.h"
#include "lwip/netif.h"
#include "net/netif.h"
#include "femtocontainer/femtocontainer.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief   Representation of a network interface
 */
typedef struct {
    netif_t common_netif;               /**< network interface descriptor */
    struct netif lwip_netif;            /**< lwIP interface data */
    /**
     * @brief   Makes lwip_netif accessible to the VM (see setup_netif())
     *
     * TODO: lwip_netif lives in host memory and is exposed to all VM flows.
     * Cleaner: allocate struct netif in VM memory and keep a pointer here.
     */
    f12r_mem_region_t vm_region;
    rmutex_t lock;                      /**< lock for the interface */
    event_t ev_isr;                     /**< ISR event */
    event_t ev_link;                    /**< link state changed */
    volatile bool link_up;              /**< link state to report with ev_link */
#ifdef MODULE_BHP_EVENT
    bhp_event_t bhp;                    /**< IPC Bottom Half Processor */
#endif
#if (IS_USED(MODULE_NETDEV_NEW_API))
    thread_t *thread_doing_tx;          /**< The thread currently doing TX */
    mutex_t tx_lock;                    /**< serializes TX up to confirm_send() */
#endif
} lwip_netif_t;

/**
 * @brief   Init the LWIP netif network device lock.
 *
 * @param[in]   netif pointer to the LWIP network interface
 */
static inline void lwip_netif_dev_lock_init(struct netif *netif)
{
    lwip_netif_t *compat_netif = container_of(netif, lwip_netif_t, lwip_netif);
    rmutex_init(&compat_netif->lock);
#if (IS_USED(MODULE_NETDEV_NEW_API))
    mutex_init(&compat_netif->tx_lock);
#endif
}

/**
 * @brief   Acquire the LWIP netif network device.
 *
 * @param[out]   netif pointer to the LWIP network interface
 */
static inline void lwip_netif_dev_acquire(struct netif *netif)
{
    lwip_netif_t *compat_netif = container_of(netif, lwip_netif_t, lwip_netif);
    rmutex_lock(&compat_netif->lock);
}

/**
 * @brief   Release the LWIP netif network device.
 *
 * @param[out]   netif pointer to the LWIP network interface
 */
static inline void lwip_netif_dev_release(struct netif *netif)
{
    lwip_netif_t *compat_netif = container_of(netif, lwip_netif_t, lwip_netif);
    rmutex_unlock(&compat_netif->lock);
}

#ifdef __cplusplus
}
#endif

/** @} */
