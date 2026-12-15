/* SPDX-License-Identifier: Apache-2.0
 * Linux contact adapter. Keep queue ownership and BP custody in BPLib.
 * UDP sessions do not share TCP connection state or locks.
 */
#include "bpnode_ltp.h"
#include "bpnode_video_sink.h"
#include "bplib_ltp_cla.h"
#ifdef BPNODE_ENABLE_FIVE_NODE_DEMO
#include "bpnode_demo.h"
#endif
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>

/* The lifecycle task can stop a contact while a child is processing a bundle.
 * Never hold this lock across BPLib admission or the outbound report wait. */
static pthread_mutex_t lifecycle = PTHREAD_MUTEX_INITIALIZER;
static struct
{
    BP_LtpRx *rx;
    uint64_t generation;
    uint64_t engine;
#ifdef BPNODE_ENABLE_EPP
    int epp;
#endif
} contacts[BPLIB_MAX_NUM_CONTACTS];

/** Parse a positive decimal engine number without accepting signs or trailing junk. */
static uint64_t engine_number(const char *key)
{
    const char *s = getenv(key);
    if (!s || !*s || s[strspn(s, "0123456789")]) return 0;
    errno = 0;
    unsigned long long n = strtoull(s, NULL, 10);
    return errno ? 0 : n;
}

BPLib_Status_t BPNode_LtpStart(uint32 id)
{
    const BPLib_CLA_ContactsSet_t *cfg = &BPNode_AppData.ConfigPtrs.ContactsConfigPtr->ContactSet[id];
    if (!memchr(cfg->ClaInAddr, 0, sizeof(cfg->ClaInAddr)) ||
        !memchr(cfg->ClaOutAddr, 0, sizeof(cfg->ClaOutAddr)) || !cfg->ClaInPort || !cfg->ClaOutPort)
        return BPLIB_CLA_IO_ERROR;

    char key[48];
    snprintf(key, sizeof(key), "BPNODE_LTP_PEER_%u", (unsigned)id);
    uint64_t local = engine_number("BPNODE_LTP_ENGINE_ID");
    uint64_t peer = engine_number(key);
#ifdef BPNODE_ENABLE_FIVE_NODE_DEMO
    if (getenv("BPNODE_DEMO_LTP"))
    {
        /* The linear lab reserves private engine numbers and uses contact
         * zero upstream, except on the source which has only a downlink. */
        uint64_t node = engine_number("BPNODE_DEMO_NODE");
        if (!node || node > 5) return BPLIB_CLA_IO_ERROR;
        local = 2097152 + node;
        peer = (id == 0 && node > 1) ? local - 1 : local + 1;
    }
#endif
    if (!local || !peer || local == peer) return BPLIB_CLA_IO_ERROR;
    /* An explicitly requested encapsulated contact cannot fall back to raw LTP. */
    snprintf(key, sizeof(key), "BPNODE_LTP_EPP_%u", (unsigned)id);
    const char *mode = getenv(key);
#ifdef BPNODE_ENABLE_FIVE_NODE_DEMO
    if (getenv("BPNODE_DEMO_LTP")) mode = getenv("BPNODE_DEMO_EPP");
#endif
    if (mode && strcmp(mode, "1")) return BPLIB_CLA_IO_ERROR;
#ifndef BPNODE_ENABLE_EPP
    if (mode) return BPLIB_CLA_IO_ERROR;
#endif
    pthread_mutex_lock(&lifecycle);
    if (!contacts[id].rx)
    {
#ifdef BPNODE_ENABLE_EPP
        contacts[id].epp = mode != NULL;
        if (contacts[id].epp)
            contacts[id].rx = BP_LtpOpenEpp(cfg->ClaInAddr, cfg->ClaInPort, cfg->ClaOutAddr, peer);
        else
#endif
            contacts[id].rx = BP_LtpOpen(cfg->ClaInAddr, cfg->ClaInPort, cfg->ClaOutAddr, peer);
        contacts[id].engine = local;
    }
    int ready = contacts[id].rx != NULL;
    pthread_mutex_unlock(&lifecycle);
    return ready ? BPLIB_SUCCESS : BPLIB_CLA_IO_ERROR;
}

void BPNode_LtpStop(uint32 id)
{
    pthread_mutex_lock(&lifecycle);
    BP_LtpClose(contacts[id].rx);
    contacts[id].rx = NULL;
    ++contacts[id].generation;
    pthread_mutex_unlock(&lifecycle);
}

BPLib_Status_t BPNode_LtpReceive(uint32 id, size_t *size)
{
    void *wire = BPNode_AppData.ClaInData[id].PSP_Buffer;
    const size_t capacity = sizeof(BPNode_AppData.ClaInData[id].PSP_Buffer);
    pthread_mutex_lock(&lifecycle);
    uint64_t gen = contacts[id].generation;
    int n = BP_LtpPoll(contacts[id].rx, wire, capacity);
    pthread_mutex_unlock(&lifecycle);
    if (n <= 0) return n ? BPLIB_CLA_IO_ERROR : BPLIB_TIMEOUT;

    *size = (size_t)n;
    BPLib_Status_t status = BPLIB_SUCCESS;
#ifdef BPNODE_ENABLE_FIVE_NODE_DEMO
    status = BPNode_DemoCommitReport(wire, *size);
    if (status == BPLIB_SUCCESS) status = BPNode_DemoWire(false, wire, capacity, size);
#endif
#ifdef BPNODE_VIDEO_SINK_ENABLE
    if (status == BPLIB_SUCCESS) status = BPNode_VideoSink_Write(&BPNode_AppData.BplibInst, wire, *size);
#endif
    if (status == BPLIB_SUCCESS) status = BPLib_CLA_Ingress(&BPNode_AppData.BplibInst, id, wire, *size, 0);
    pthread_mutex_lock(&lifecycle);
    if (gen == contacts[id].generation) BP_LtpFinish(contacts[id].rx, status == BPLIB_SUCCESS);
    pthread_mutex_unlock(&lifecycle);
    return status;
}

BPLib_Status_t BPNode_LtpSend(uint32 id, const void *wire, size_t size)
{
    const BPLib_CLA_ContactsSet_t *cfg = &BPNode_AppData.ConfigPtrs.ContactsConfigPtr->ContactSet[id];
    pthread_mutex_lock(&lifecycle);
    uint64_t local = contacts[id].rx ? contacts[id].engine : 0;
#ifdef BPNODE_ENABLE_EPP
    int epp = contacts[id].epp;
#endif
    pthread_mutex_unlock(&lifecycle);
#ifdef BPNODE_ENABLE_EPP
    if (epp)
        return BP_LtpSendEpp(cfg->ClaOutAddr, cfg->ClaOutPort, local, wire, size, 1000) == 0
                   ? BPLIB_SUCCESS : BPLIB_CLA_IO_ERROR;
#endif
    return BP_LtpSend(cfg->ClaOutAddr, cfg->ClaOutPort, local, wire, size, 1000) == 0
               ? BPLIB_SUCCESS : BPLIB_CLA_IO_ERROR;
}
