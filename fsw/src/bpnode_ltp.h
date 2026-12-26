/* SPDX-License-Identifier: Apache-2.0
 * Native BPNode LTP hooks. Called only for BPLib_LTP_CLA contacts. */
#ifndef BPNODE_LTP_H
#define BPNODE_LTP_H
#include "bpnode_app.h"

/** Bind a receiver for a configured duplex contact. Return an error for invalid engine IDs. */
BPLib_Status_t BPNode_LtpStart(uint32 id);
/** Link-state cue for a temporary scheduled blackout. Resume with true.
 * Keep the contact started. A hard stop cancels the in-flight transfer. */
void BPNode_LtpSetAvailable(uint32 id, bool available);
/** Close the receiver and discard volatile link state. Safe on repeated teardown. */
void BPNode_LtpStop(uint32 id);
/* Bound reverse-path waits in one-millisecond slices after a send. */
#ifndef BPNODE_LTP_REPLY_RECHECKS
#define BPNODE_LTP_REPLY_RECHECKS 25u
#endif
/* Retain interest for three cycles to cover a late custody signal. */
#define BPNODE_LTP_REPLY_WINDOW_MS (3u * BPNODE_LTP_REPLY_RECHECKS)
/** Wait outside the lifecycle lock. Return budget consumed, or zero to stop. */
uint32 BPNode_LtpWait(uint32 id, uint32 budget);
/** True during the short reply window for a live, unpaused contact. */
bool BPNode_LtpExpectReply(uint32 id);
/** Poll a bounded batch up to one block and report reception only after BPLib ingress succeeds. */
BPLib_Status_t BPNode_LtpReceive(uint32 id, size_t *size);
/** Wait for a report or transfer ticket ownership by setting *deferred. NULL forces serial I/O. */
BPLib_Status_t BPNode_LtpSend(uint32 id, const void *wire, size_t size, int64_t ticket, bool *deferred);
/** Join the partial window before leaving this CLA Out cycle. */
BPLib_Status_t BPNode_LtpDrain(uint32 id);
#endif
