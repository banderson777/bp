#ifndef BPNODE_DEMO_H
#define BPNODE_DEMO_H
#include "bpnode_app.h"
/* Optional Linux lab mode, enabled only in the dedicated demonstration build. */
CFE_Status_t BPNode_DemoConfigure(void);
/* Initialize the configured source, relay or sink before exchanging data. */
CFE_Status_t BPNode_DemoStart(void);
/** Feed the next source ADUs when its contact is ready; other nodes do nothing.
 * Call from the BPNode scheduler task. A failed record stays at the head of
 * the queue for a later tick. */
void BPNode_DemoTick(void);
#ifdef BPNODE_LTP_OVERLAP_SYNC
/** Join the optional LTP file sync helper after child shutdown. */
void BPNode_DemoStopSync(void);
#endif
const char *BPNode_DemoNodeEid(void);
/* Apply the configured wire processing to the outgoing bundle. */
BPLib_Status_t BPNode_DemoWire(bool outgoing, void *data, size_t capacity, size_t *size);
/* Finish local report processing before confirming receipt. */
BPLib_Status_t BPNode_DemoCommitReport(void *data, size_t size);
#if defined(BPNODE_ENABLE_EPP) || defined(BPNODE_ENABLE_LTP)
/** Apply the configured hop policy. A zero output length retains the data wire. */
BPLib_Status_t BPNode_DemoPacketPolicy(uint32 id, bool outgoing, const void *wire, size_t size,
                                   void *output, size_t capacity, size_t *length);
#endif
/* Check whether the scenario requests a dropped custody signal. */
bool BPNode_DemoDropCcs(const void *data, size_t size);
#endif
