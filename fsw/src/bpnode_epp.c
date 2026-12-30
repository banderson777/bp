/* SPDX-License-Identifier: Apache-2.0
 * DIG DTN.5.00173 and DTN.6.15271. Contact index selects the managed
 * packet-service channel. Only the host simulator knows its UDP endpoint.
 */
#include "bpnode_epp.h"
#include "bpnode_video_sink.h"
#include "bplib_epp_cla.h"
#ifdef BPNODE_ENABLE_FIVE_NODE_DEMO
#include "bpnode_demo.h"
#endif
#include <pthread.h>
#include <string.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>

/* Only nonblocking channel operations run under this lock. Never hold it
 * through security processing, application callbacks or queue admission. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static BP_EppLink *links[BPLIB_MAX_NUM_CONTACTS];

static struct
{
    int watch;
    uint64_t generation;
    unsigned budget;
} turns[BPLIB_MAX_NUM_CONTACTS];

/* The explicit worker cadence keeps one direct packet per wakeup. */
static unsigned receive_budget(void)
{
    const char *value = getenv("BPNODE_EPP_RX_BUDGET");
    if (!value) return 4;
    if (!*value || value[strspn(value, "0123456789")]) return 0;
    unsigned long n = strtoul(value, NULL, 10);
    return n <= 32 ? (unsigned)n : 0;
}

#ifdef BPNODE_ENABLE_SPP
/* Read a per-contact override first. Do not silently substitute a larger
 * allocation or worker allowance for an invalid limit. */
static bool spp_limit(const char *name, uint32 id, unsigned fallback, unsigned max, unsigned *out)
{
    char key[64];
    int n = snprintf(key, sizeof(key), "%s_%u", name, (unsigned)id);
    if (n < 0 || (size_t)n >= sizeof(key)) return false;
    const char *value = getenv(key);
    if (!value) value = getenv(name);
    if (!value) { *out = fallback; return true; }
    if (!*value || value[strspn(value, "0123456789")]) return false;
    unsigned long parsed = strtoul(value, NULL, 10);
    if (parsed > max) return false;
    *out = (unsigned)parsed;
    return true;
}
#endif

/* Wait on a borrowed readiness watch outside the lifecycle lock. Contact
 * teardown can release its port immediately. Discard stale wakeups. */
unsigned BPNode_EppTurn(uint32 id)
{
    if (id >= BPLIB_MAX_NUM_CONTACTS) return 0;
    pthread_mutex_lock(&lock);
    unsigned budget = links[id] ? turns[id].budget : 0;
    uint64_t generation = turns[id].generation;
    int watch = -1;
#ifdef BPNODE_ENABLE_SPP
    /* A previous turn may have emptied the kernel queue without exhausting
     * the software FIFO. Never sleep on an empty socket in that case. */
    if (budget && (BP_SppQueued(links[id]) || turns[id].watch < 0))
    {
        BP_SppPrefetch(links[id]);
        pthread_mutex_unlock(&lock);
        return budget;
    }
#endif
    if (budget && turns[id].watch >= 0)
    {
        watch = fcntl(turns[id].watch, F_DUPFD_CLOEXEC, 0);
#ifdef BPNODE_ENABLE_SPP
        if (watch < 0) BP_SppPrefetch(links[id]);
#endif
    }
    pthread_mutex_unlock(&lock);
    if (watch < 0) return budget; /* paced mode or nonblocking fallback */
    struct pollfd pfd = {.fd = watch, .events = POLLIN};
    int ready = poll(&pfd, 1, 10);
    close(watch);
    if (ready <= 0 || !(pfd.revents & POLLIN)) return 0;
    pthread_mutex_lock(&lock);
    bool current = generation == turns[id].generation && links[id];
#ifdef BPNODE_ENABLE_SPP
    if (current) BP_SppPrefetch(links[id]);
#endif
    pthread_mutex_unlock(&lock);
    return current ? budget : 0;
}

/* Prepare the managed packet channel for the contact. */
BPLib_Status_t BPNode_EppStart(uint32 id)
{
    unsigned budget = receive_budget();
    if (!budget || id >= BPLIB_MAX_NUM_CONTACTS) return BPLIB_CLA_IO_ERROR;
    const BPLib_CLA_ContactsSet_t *cfg = &BPNode_AppData.ConfigPtrs.ContactsConfigPtr->ContactSet[id];
    if (!cfg->ClaInPort || !memchr(cfg->ClaInAddr, 0, sizeof(cfg->ClaInAddr)) ||
        !memchr(cfg->ClaOutAddr, 0, sizeof(cfg->ClaOutAddr))) return BPLIB_CLA_IO_ERROR;
    bool paced = getenv("BPNODE_WORKER_SLEEP_MS") != NULL;
#ifdef BPNODE_ENABLE_SPP
    unsigned slots = 0, bytes = 0;
    if (cfg->CLAType == BPLib_SPP_CLA)
    {
        unsigned fallback = getenv("BPNODE_EPP_RX_BUDGET") ? budget : 8;
        if (!spp_limit("BPNODE_SPP_RX_BUDGET", id, fallback, 32, &budget) || !budget ||
            !spp_limit("BPNODE_SPP_RX_SLOTS", id, 128, BP_SPP_RX_MAX_SLOTS, &slots) ||
            !spp_limit("BPNODE_SPP_RCVBUF", id, 212992, BP_SPP_RX_MAX_BYTES, &bytes))
            return BPLIB_CLA_IO_ERROR;
        if (paced) slots = 0;
    }
#endif
#if defined(BPNODE_ENABLE_FIVE_NODE_DEMO) && defined(BPNODE_ENABLE_SPP)
    int reported = -1;
#endif
    pthread_mutex_lock(&lock);
    if (!links[id])
    {
        links[id] = BP_EppOpen(cfg->ClaInAddr, cfg->ClaInPort, cfg->ClaOutAddr, cfg->ClaOutPort);
#ifdef BPNODE_ENABLE_SPP
        if (cfg->CLAType == BPLib_SPP_CLA)
        {
            int effective = BP_SppConfigure(links[id], cfg->SppApid, cfg->SppType) ? -1 :
                            BP_SppBuffer(links[id], slots, bytes);
            if (effective < 0)
            {
                BP_EppClose(links[id]);
                links[id] = NULL;
            }
#ifdef BPNODE_ENABLE_FIVE_NODE_DEMO
            else reported = effective;
#endif
        }
#endif
        turns[id].watch = paced ? -1 : BP_EppWatch(links[id]);
        turns[id].budget = paced ? 1 : budget;
    }
    int ready = links[id] != NULL;
    pthread_mutex_unlock(&lock);
#if defined(BPNODE_ENABLE_FIVE_NODE_DEMO) && defined(BPNODE_ENABLE_SPP)
    if (reported >= 0)
        printf("SPP receive contact=%u budget=%u slots=%u rcvbuf=%d\n",
               (unsigned)id, paced ? 1 : budget, slots, reported);
#endif
    return ready ? BPLIB_SUCCESS : BPLIB_CLA_IO_ERROR;
}

/* Release the packet channel after processing stops. */
void BPNode_EppStop(uint32 id)
{
    pthread_mutex_lock(&lock);
    if (links[id] && turns[id].watch >= 0) close(turns[id].watch);
    ++turns[id].generation;
    BP_EppClose(links[id]);
    links[id] = NULL;
    pthread_mutex_unlock(&lock);
}

/* Encapsulate an outbound payload on the configured channel. */
BPLib_Status_t BPNode_EppSend(uint32 id, const void *wire, size_t size)
{
#ifdef BPNODE_ENABLE_FIVE_NODE_DEMO
    uint8_t signed_wire[BP_EPP_LINK_MAX];
    size_t length;
    BPLib_Status_t status = BPNode_DemoPacketPolicy(id, true, wire, size, signed_wire, sizeof(signed_wire), &length);
    if (status != BPLIB_SUCCESS) return status;
    if (length) { wire = signed_wire; size = length; }
#endif
    pthread_mutex_lock(&lock);
    int result = BP_EppSend(links[id], wire, size);
    pthread_mutex_unlock(&lock);
    return result == 0 ? BPLIB_SUCCESS : BPLIB_CLA_IO_ERROR;
}

/* Read the next payload from the managed packet channel. */
BPLib_Status_t BPNode_EppReceive(uint32 id, size_t *size)
{
    void *wire = BPNode_AppData.ClaInData[id].PSP_Buffer;
    size_t capacity = sizeof(BPNode_AppData.ClaInData[id].PSP_Buffer);
    pthread_mutex_lock(&lock);
    int n = BP_EppPoll(links[id], wire, capacity);
    pthread_mutex_unlock(&lock);
    if (n <= 0) return n ? BPLIB_CLA_IO_ERROR : BPLIB_TIMEOUT;

    *size = (size_t)n;
    BPLib_Status_t status = BPLIB_SUCCESS;
#ifdef BPNODE_ENABLE_FIVE_NODE_DEMO
    size_t length;
    status = BPNode_DemoPacketPolicy(id, false, wire, *size, wire, capacity, &length);
    if (status != BPLIB_SUCCESS) return status;
    if (length) *size = length;
    status = BPNode_DemoCommitReport(wire, *size);
    if (status == BPLIB_SUCCESS) status = BPNode_DemoWire(false, wire, capacity, size);
#endif
#ifdef BPNODE_VIDEO_SINK_ENABLE
    if (status == BPLIB_SUCCESS) status = BPNode_VideoSink_Write(&BPNode_AppData.BplibInst, wire, *size);
#endif
    if (status == BPLIB_SUCCESS) status = BPLib_CLA_Ingress(&BPNode_AppData.BplibInst, id, wire, *size, 0);
    return status;
}
