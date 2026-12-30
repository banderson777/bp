/** @file Test-only boundaries for isolated BPNode units. Never open a
 * socket, provision a key or start a worker. The integration and native
 * tests exercise the real adapters. UT_DEFAULT_IMPL records each call. */
#include "bpnode_demo.h"
#include "bpnode_epp.h"
#include "bpnode_ltp.h"
#include "bpnode_video_sink.h"
#include "bplib_tcp_cla.h"
#include "bplib_bsl_security.h"
#include "utstubs.h"

/* Keep the CLA output runner independent of the demo and socket runtime. */
BPLib_Status_t BPNode_DemoWire(bool outgoing, void *data, size_t capacity, size_t *size)
{
    (void)outgoing;
    (void)data;
    (void)capacity;
    (void)size;
    return UT_DEFAULT_IMPL(BPNode_DemoWire);
}

/** Select the test disposition for a borrowed CCS without modifying its bytes. */
bool BPNode_DemoDropCcs(const void *data, size_t size)
{
    (void)data;
    (void)size;
    return UT_DEFAULT_IMPL(BPNode_DemoDropCcs);
}

/** Simulate loading a lab configuration without reading process settings. */
CFE_Status_t BPNode_DemoConfigure(void) { return UT_DEFAULT_IMPL(BPNode_DemoConfigure); }

/** Inject the result of starting the optional lab workers. */
CFE_Status_t BPNode_DemoStart(void) { return UT_DEFAULT_IMPL(BPNode_DemoStart); }

/** Count demo file helper shutdowns. */
void BPNode_DemoStopSync(void) { (void)UT_DEFAULT_IMPL(BPNode_DemoStopSync); }

/** Count scheduler ticks without submitting live data. */
void BPNode_DemoTick(void) { (void)UT_DEFAULT_IMPL(BPNode_DemoTick); }

/** Return an immutable administrative EID for contact setup. */
const char *BPNode_DemoNodeEid(void) { return "ipn:10.0"; }

/** Model durable report acceptance without accessing the filesystem. */
BPLib_Status_t BPNode_DemoCommitReport(void *data, size_t size)
{
    (void)data;
    (void)size;
    return UT_DEFAULT_IMPL(BPNode_DemoCommitReport);
}

/** Record shutdown without touching the host BSL key store. */
void BPLib_BSL_SecurityClose(void) { (void)UT_DEFAULT_IMPL(BPLib_BSL_SecurityClose); }

/** Count sink teardown without opening a video file. */
void BPNode_VideoSink_Close(void) { (void)UT_DEFAULT_IMPL(BPNode_VideoSink_Close); }

/** Record contact teardown without closing a real descriptor. */
void BPLib_TCPCLA_Close(BPLib_TCPCLA_t *cla)
{
    (void)cla;
    (void)UT_DEFAULT_IMPL(BPLib_TCPCLA_Close);
}

/** Preserve protocol selection for the caller and inject initialization status. */
BPLib_Status_t BPLib_TCPCLA_InitConfig(BPLib_TCPCLA_t *cla, size_t max, uint32_t contact,
                                      BPLib_TCPCLA_Protocol_t protocol, const char *node,
                                      uint64_t segment, uint64_t transfer, uint16_t keepalive)
{
    (void)max;
    (void)contact;
    (void)node;
    (void)segment;
    (void)transfer;
    (void)keepalive;
    cla->Protocol = protocol;
    return UT_DEFAULT_IMPL(BPLib_TCPCLA_InitConfig);
}

/** Inject the active open result without resolving the supplied hostname. */
BPLib_Status_t BPLib_TCPCLA_Connect(BPLib_TCPCLA_t *cla, const char *host, uint16_t port, uint32_t timeout)
{
    (void)cla;
    (void)host;
    (void)port;
    (void)timeout;
    return UT_DEFAULT_IMPL(BPLib_TCPCLA_Connect);
}

/** Model a listening endpoint without binding a port. */
BPLib_Status_t BPLib_TCPCLA_Listen(BPLib_TCPCLA_t *cla, const char *host, uint16_t port, int backlog)
{
    (void)cla;
    (void)host;
    (void)port;
    (void)backlog;
    return UT_DEFAULT_IMPL(BPLib_TCPCLA_Listen);
}

/** Supply the configured passive open result without waiting for a peer. */
BPLib_Status_t BPLib_TCPCLA_Accept(BPLib_TCPCLA_t *cla, uint32_t timeout)
{
    (void)cla;
    (void)timeout;
    return UT_DEFAULT_IMPL(BPLib_TCPCLA_Accept);
}

/** Record negotiation and inject its result independently of connection setup. */
BPLib_Status_t BPLib_TCPCLA_SessionStart(BPLib_TCPCLA_t *cla, bool active, uint32_t timeout)
{
    (void)cla;
    (void)active;
    (void)timeout;
    return UT_DEFAULT_IMPL(BPLib_TCPCLA_SessionStart);
}

/** Never invent a received bundle. Default to an unsuccessful read with zero bytes. */
BPLib_Status_t BPLib_TCPCLA_TryReceive(BPLib_TCPCLA_t *cla, void *bundle,
                                      size_t capacity, size_t *size, uint32_t timeout)
{
    (void)cla;
    (void)bundle;
    (void)capacity;
    (void)timeout;
    *size = 0;
    return UT_DEFAULT_IMPL_RC(BPLib_TCPCLA_TryReceive, BPLIB_ERROR);
}

/** Record the isolated Epp Start operation without starting a transport. */
BPLib_Status_t BPNode_EppStart(uint32 id)
{
    (void)id;
    return UT_DEFAULT_IMPL(BPNode_EppStart);
}

/** Record the isolated Epp Stop operation without starting a transport. */
void BPNode_EppStop(uint32 id)
{
    (void)id;
    (void)UT_DEFAULT_IMPL(BPNode_EppStop);
}

/** Return the configured ingress credits without waiting for a packet. */
unsigned BPNode_EppTurn(uint32 id)
{
    (void)id;
    return UT_DEFAULT_IMPL(BPNode_EppTurn);
}

/** Record the isolated Epp Receive operation without starting a transport. */
BPLib_Status_t BPNode_EppReceive(uint32 id, size_t *size)
{
    (void)id;
    (void)size;
    return UT_DEFAULT_IMPL(BPNode_EppReceive);
}

/** Record the isolated Epp Send operation without starting a transport. */
BPLib_Status_t BPNode_EppSend(uint32 id, const void *wire, size_t size)
{
    (void)id;
    (void)wire;
    (void)size;
    return UT_DEFAULT_IMPL(BPNode_EppSend);
}

/** Record the isolated Ltp Start operation without starting a transport. */
BPLib_Status_t BPNode_LtpStart(uint32 id)
{
    (void)id;
    return UT_DEFAULT_IMPL(BPNode_LtpStart);
}

/** Record the isolated Ltp Stop operation without starting a transport. */
void BPNode_LtpStop(uint32 id)
{
    (void)id;
    (void)UT_DEFAULT_IMPL(BPNode_LtpStop);
}

/** Simulate a readiness wait consuming part or all of the budget. */
uint32 BPNode_LtpWait(uint32 id, uint32 budget)
{
    (void)id;
    (void)budget;
    return UT_DEFAULT_IMPL(BPNode_LtpWait);
}

/** Supply a bounded active-send hint to the input worker. */
bool BPNode_LtpExpectReply(uint32 id)
{
    (void)id;
    return UT_DEFAULT_IMPL(BPNode_LtpExpectReply);
}

/** Record the isolated Ltp Receive operation without starting a transport. */
BPLib_Status_t BPNode_LtpReceive(uint32 id, size_t *size)
{
    (void)id;
    BPLib_Status_t status = UT_DEFAULT_IMPL(BPNode_LtpReceive);
    if (status == BPLIB_SUCCESS) UT_Stub_CopyToLocal(UT_KEY(BPNode_LtpReceive), size, sizeof(*size));
    return status;
}

/** Record the isolated Ltp Send operation without starting a transport. */
BPLib_Status_t BPNode_LtpSend(uint32 id, const void *wire, size_t size, int64_t ticket, bool *deferred)
{
    (void)ticket;
    (void)deferred;
    (void)id;
    (void)wire;
    (void)size;
    return UT_DEFAULT_IMPL(BPNode_LtpSend);
}

/* Process queued LTP transmissions before returning control. */
BPLib_Status_t BPNode_LtpDrain(uint32 id)
{
    (void)id;
    return BPLIB_SUCCESS;
}

/** Record the isolated Ltp SetAvailable operation without starting a transport. */
void BPNode_LtpSetAvailable(uint32 id, bool available)
{
    (void)id;
    (void)available;
    (void)UT_DEFAULT_IMPL(BPNode_LtpSetAvailable);
}
