/* SPDX-License-Identifier: Apache-2.0
 * Native BPNode LTP hooks. Called only for BPLib_LTP_CLA contacts. */
#ifndef BPNODE_LTP_H
#define BPNODE_LTP_H
#include "bpnode_app.h"

/** Bind a receiver for a configured duplex contact. Return an error for invalid engine IDs. */
BPLib_Status_t BPNode_LtpStart(uint32 id);
/** Close the receiver and discard volatile link state. Safe on repeated teardown. */
void BPNode_LtpStop(uint32 id);
/** Poll one datagram and report reception only after BPLib ingress succeeds. */
BPLib_Status_t BPNode_LtpReceive(uint32 id, size_t *size);
/** Transmit an encoded bundle and wait for the full report. The caller owns the egress ticket. */
BPLib_Status_t BPNode_LtpSend(uint32 id, const void *wire, size_t size);
#endif
