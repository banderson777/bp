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
#include <poll.h>
#include <unistd.h>
#include <limits.h>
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
    int64_t last_send_ms;
    uint64_t engine;
    BP_LtpOptions options;
    bool paused;
    uint32_t width;
    uint32_t rx_budget;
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

/** A contact-specific decimal setting overrides its mission-wide default.
 * Zero is valid for automatic timers, no retries, or disabled suspension. */
static int setting(uint32 id, const char *suffix, uint32_t *value)
{
    char key[96];
    snprintf(key, sizeof(key), "BPNODE_LTP_%s_%u", suffix, (unsigned)id);
    const char *s = getenv(key);
    if (!s)
    {
        snprintf(key, sizeof(key), "BPNODE_LTP_%s", suffix);
        s = getenv(key);
    }
    if (!s) return 0;
    if (!*s || s[strspn(s, "0123456789")]) return -1;
    errno = 0;
    unsigned long long n = strtoull(s, NULL, 10);
    if (errno || n > UINT32_MAX) return -1;
    *value = (uint32_t)n;
    return 0;
}

/** Copy the link policy once per contact generation. */
static int options(uint32 id, BP_LtpOptions *o)
{
    *o = (BP_LtpOptions)BP_LTP_DEFAULTS;
    return setting(id, "ONE_WAY_LIGHT_TIME_MS", &o->one_way_ms) ||
           setting(id, "PROCESSING_MARGIN_MS", &o->margin_ms) ||
           setting(id, "CHECKPOINT_TIMEOUT_MS", &o->checkpoint_ms) ||
           setting(id, "REPORT_TIMEOUT_MS", &o->report_ms) ||
           setting(id, "MAX_RETRIES", &o->max_retries) ||
           setting(id, "MAX_SEGMENT_BYTES", &o->segment_bytes) ||
           setting(id, "MAX_ACTIVE_SESSIONS", &o->sessions) ||
           setting(id, "SUSPEND_ON_CONTACT_LOSS", &o->suspend) ||
           BP_LtpResolve(o, o);
}

/** A planned interruption preserves the open socket, assembly and retry
 * state. Explicit ContactStop instead invalidates this generation. */
void BPNode_LtpSetAvailable(uint32 id, bool available)
{
    if (id >= BPLIB_MAX_NUM_CONTACTS) return;
    pthread_mutex_lock(&lifecycle);
    contacts[id].paused = !available;
    if (!available) contacts[id].last_send_ms = -1;
    BP_LtpAvailable(contacts[id].rx, available);
    pthread_mutex_unlock(&lifecycle);
}

/* Track the worker responsible for outbound session processing. */
typedef struct { uint32 id; uint64_t generation; } SendOwner;

/** Check for shutdown or a temporary loss without retaining the lock
 * during any network operation or waiting on a closed contact. */
static int gate(void *context)
{
    SendOwner *owner = context;
    uint32 id = owner->id;
    pthread_mutex_lock(&lifecycle);
    int result = !contacts[id].rx || contacts[id].generation != owner->generation
                     ? -1 : !contacts[id].paused;
    pthread_mutex_unlock(&lifecycle);
    return result;
}

/* Open the configured LTP engine before submitting blocks. */
BPLib_Status_t BPNode_LtpStart(uint32 id)
{
    BP_LtpOptions policy;
    uint32_t width = 1, rx_budget = 32;
    if (id >= BPLIB_MAX_NUM_CONTACTS || options(id, &policy) ||
        setting(id, "RX_BUDGET", &rx_budget) || rx_budget < 1 || rx_budget > 32 ||
        setting(id, "TX_WINDOW", &width) || width < 1 || width > 8) return BPLIB_CLA_IO_ERROR;
    const BPLib_CLA_ContactsSet_t *cfg = &BPNode_AppData.ConfigPtrs.ContactsConfigPtr->ContactSet[id];
    if (!memchr(cfg->ClaInAddr, 0, sizeof(cfg->ClaInAddr)) ||
        !memchr(cfg->ClaOutAddr, 0, sizeof(cfg->ClaOutAddr)) || !cfg->ClaInPort || !cfg->ClaOutPort)
        return BPLIB_CLA_IO_ERROR;

    char key[48];
    snprintf(key, sizeof(key), "BPNODE_LTP_PEER_%u", (unsigned)id);
    uint64_t local = engine_number("BPNODE_LTP_ENGINE_ID");
    uint64_t peer = engine_number(key);
#ifdef BPNODE_ENABLE_FIVE_NODE_DEMO
    if (getenv("BPNODE_DEMO_LTP") && !getenv("BPNODE_ROVER_FLOW") && !getenv("BPNODE_FLOW_PATH"))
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
        if (contacts[id].rx && BP_LtpConfigure(contacts[id].rx, &policy))
        {
            BP_LtpClose(contacts[id].rx);
            contacts[id].rx = NULL;
        }
        contacts[id].paused = false;
        contacts[id].last_send_ms = -1;
        contacts[id].options = policy;
        contacts[id].width = width;
        contacts[id].rx_budget = rx_budget;
        contacts[id].engine = local;
    }
    int ready = contacts[id].rx != NULL;
    pthread_mutex_unlock(&lifecycle);
    return ready ? BPLIB_SUCCESS : BPLIB_CLA_IO_ERROR;
}

/* Stop LTP processing and release the contact state. */
void BPNode_LtpStop(uint32 id)
{
    pthread_mutex_lock(&lifecycle);
    BP_LtpClose(contacts[id].rx);
    contacts[id].rx = NULL;
    ++contacts[id].generation;
    pthread_mutex_unlock(&lifecycle);
}

/* Track an expected response on the active LTP contact. */
bool BPNode_LtpExpectReply(uint32 id)
{
    if (id >= BPLIB_MAX_NUM_CONTACTS) return false;
    pthread_mutex_lock(&lifecycle);
    int64_t last = contacts[id].last_send_ms;
    int64_t now = BPLib_TIME_GetMonotonicTime();
    bool recent = contacts[id].rx && !contacts[id].paused && last >= 0 &&
                  now >= last && now - last < BPNODE_LTP_REPLY_WINDOW_MS;
    pthread_mutex_unlock(&lifecycle);
    return recent;
}

/* Wait for LTP work within the caller's scheduling budget. */
uint32 BPNode_LtpWait(uint32 id, uint32 budget)
{
    if (id >= BPLIB_MAX_NUM_CONTACTS || !budget) return 0;
    unsigned wait = budget > INT_MAX ? INT_MAX : budget;
    pthread_mutex_lock(&lifecycle);
    uint64_t generation = contacts[id].generation;
    int fd = BP_LtpWatch(contacts[id].rx, &wait);
    pthread_mutex_unlock(&lifecycle);
    if (fd < 0) return OS_TaskDelay(1) == OS_SUCCESS ? 1 : 0;

    struct pollfd pfd = {.fd = fd, .events = POLLIN};
    int64_t start = BPLib_TIME_GetMonotonicTime();
    int ready = poll(&pfd, 1, (int)wait);
    int saved = errno;
    int64_t end = BPLib_TIME_GetMonotonicTime();
    close(fd);

    pthread_mutex_lock(&lifecycle);
    bool active = contacts[id].generation == generation && contacts[id].rx && !contacts[id].paused;
    pthread_mutex_unlock(&lifecycle);
    if (!active || (ready < 0 && saved != EINTR)) return 0;
    /* Charge at least one slice even on spurious wakes or rejected input.
     * The caller always polls again after consuming the last slice. */
    if (!ready && wait) return wait;
    if (start < 0 || end <= start) return 1;
    return end - start < budget ? (uint32)(end - start) : budget;
}

/* Poll the inbound LTP contact for a complete block. */
BPLib_Status_t BPNode_LtpReceive(uint32 id, size_t *size)
{
    void *wire = BPNode_AppData.ClaInData[id].PSP_Buffer;
    const size_t capacity = sizeof(BPNode_AppData.ClaInData[id].PSP_Buffer);
    pthread_mutex_lock(&lifecycle);
    uint64_t gen = contacts[id].generation;
    int n = BP_LtpPollLimited(contacts[id].rx, wire, capacity, contacts[id].rx_budget);
    pthread_mutex_unlock(&lifecycle);
    if (n <= 0) return n ? BPLIB_CLA_IO_ERROR : BPLIB_TIMEOUT;

    *size = (size_t)n;
    BPLib_Status_t status = BPLIB_SUCCESS;
#ifdef BPNODE_ENABLE_FIVE_NODE_DEMO
    /* Verify the complete block before archiving or processing a CCS.
     * Even on rejection, finish this generation's admission below with
     * false so no positive LTP report is emitted for rejected data. */
    size_t length;
    status = BPNode_DemoPacketPolicy(id, false, wire, *size, wire, capacity, &length);
    if (status == BPLIB_SUCCESS && length) *size = length;
    if (status == BPLIB_SUCCESS) status = BPNode_DemoCommitReport(wire, *size);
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

/* Each contact has one CLA Out owner. Only that cFS task manipulates the
 * window, runs packet policy and completes storage tickets. The transport
 * workers own private images and observe contact loss through gate(). */
typedef struct
{
    SendOwner owner;
    BP_LtpOptions policy;
    BPLib_CLA_ContactsSet_t config;
    uint64_t local;
    int epp;
    int64_t ticket;
    pthread_t thread;
    size_t size;
    int result;
    unsigned char wire[];
} Transfer;

static struct
{
    unsigned count;
    Transfer *jobs[8];
} windows[BPLIB_MAX_NUM_CONTACTS];

/* Process one scheduled transfer on the active contact. */
static void *transfer(void *arg)
{
    Transfer *job = arg;
    job->result = BP_LtpTransfer(job->epp, job->config.ClaOutAddr, job->config.ClaOutPort,
                                 job->local, job->wire, job->size, &job->policy, gate, &job->owner);
    return NULL;
}

/* Record the expected control response for the current exchange. */
static void expect_reply(SendOwner owner, const BPLib_CLA_ContactsSet_t *cfg)
{
    uint32 id = owner.id;
    if (cfg->RetransmitTimeout > 0 && cfg->RetransmitTimeout <= 1000)
    {
        pthread_mutex_lock(&lifecycle);
        if (contacts[id].generation == owner.generation && !contacts[id].paused)
            contacts[id].last_send_ms = BPLib_TIME_GetMonotonicTime();
        pthread_mutex_unlock(&lifecycle);
    }
}

/* Process queued LTP transmissions before returning control. */
BPLib_Status_t BPNode_LtpDrain(uint32 id)
{
    BPLib_Status_t status = BPLIB_SUCCESS;
    for (unsigned i = 0; i < windows[id].count; ++i)
    {
        Transfer *job = windows[id].jobs[i];
        /* Every joinable thread has a single owner. Never free a live image. */
        bool joined = pthread_join(job->thread, NULL) == 0;
        bool sent = joined && job->result == 0;
        if (sent) expect_reply(job->owner, &job->config);
        BPLib_Status_t done = BPLib_CLA_EgressComplete(&BPNode_AppData.BplibInst, job->ticket, sent);
        if (!sent) status = BPLIB_CLA_IO_ERROR;
        if (done != BPLIB_SUCCESS) status = done;
        if (joined) free(job);
        windows[id].jobs[i] = NULL;
    }
    windows[id].count = 0;
    return status;
}

/* Submit a block through the active outbound LTP contact. */
BPLib_Status_t BPNode_LtpSend(uint32 id, const void *wire, size_t size, int64_t ticket, bool *deferred)
{
    const BPLib_CLA_ContactsSet_t *cfg = &BPNode_AppData.ConfigPtrs.ContactsConfigPtr->ContactSet[id];
    pthread_mutex_lock(&lifecycle);
    uint64_t local = contacts[id].rx ? contacts[id].engine : 0;
    uint32_t width = contacts[id].width;
    SendOwner owner = {id, contacts[id].generation};
    BP_LtpOptions policy = contacts[id].options;
    int epp = 0;
#ifdef BPNODE_ENABLE_EPP
    epp = contacts[id].epp;
#endif
    pthread_mutex_unlock(&lifecycle);
#ifdef BPNODE_ENABLE_FIVE_NODE_DEMO
    /* Authenticate the BP signal once before segmentation. Neither a
     * repair nor a report should cause a separate BPSec transformation. */
    uint8_t signed_wire[BP_LTP_MAX];
    size_t length;
    BPLib_Status_t status = BPNode_DemoPacketPolicy(id, true, wire, size, signed_wire,
                                                   sizeof(signed_wire), &length);
    if (status != BPLIB_SUCCESS) return status;
    if (length)
    {
        wire = signed_wire;
        size = length;
    }
#endif
    if (deferred && width > 1)
    {
        if (!local || size > BP_LTP_MAX || windows[id].count >= width) return BPLIB_CLA_IO_ERROR;
        Transfer *job = malloc(sizeof(*job) + size);
        if (!job) return BPLIB_CLA_IO_ERROR;
        job->owner = owner;
        job->policy = policy;
        job->config = *cfg;
        job->local = local;
        job->epp = epp;
        job->size = size;
        job->ticket = ticket;
        memcpy(job->wire, wire, size);
        if (pthread_create(&job->thread, NULL, transfer, job))
        {
            free(job);
            return BPLIB_CLA_IO_ERROR;
        }
        windows[id].jobs[windows[id].count++] = job;
        *deferred = true;
        return windows[id].count == width ? BPNode_LtpDrain(id) : BPLIB_SUCCESS;
    }
    if (BP_LtpTransfer(epp, cfg->ClaOutAddr, cfg->ClaOutPort, local, wire, size,
                       &policy, gate, &owner) != 0) return BPLIB_CLA_IO_ERROR;

    expect_reply(owner, cfg);
    return BPLIB_SUCCESS;
}
