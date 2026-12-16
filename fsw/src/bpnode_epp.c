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

/* Only nonblocking channel operations run under this lock. Never hold it
 * through security processing, application callbacks or queue admission. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static BP_EppLink *links[BPLIB_MAX_NUM_CONTACTS];

BPLib_Status_t BPNode_EppStart(uint32 id)
{
    const BPLib_CLA_ContactsSet_t *cfg = &BPNode_AppData.ConfigPtrs.ContactsConfigPtr->ContactSet[id];
    if (!cfg->ClaInPort || !memchr(cfg->ClaInAddr, 0, sizeof(cfg->ClaInAddr)) ||
        !memchr(cfg->ClaOutAddr, 0, sizeof(cfg->ClaOutAddr))) return BPLIB_CLA_IO_ERROR;
    pthread_mutex_lock(&lock);
    if (!links[id])
        links[id] = BP_EppOpen(cfg->ClaInAddr, cfg->ClaInPort, cfg->ClaOutAddr, cfg->ClaOutPort);
    int ready = links[id] != NULL;
    pthread_mutex_unlock(&lock);
    return ready ? BPLIB_SUCCESS : BPLIB_CLA_IO_ERROR;
}

void BPNode_EppStop(uint32 id)
{
    pthread_mutex_lock(&lock);
    BP_EppClose(links[id]);
    links[id] = NULL;
    pthread_mutex_unlock(&lock);
}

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
