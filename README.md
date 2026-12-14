# core Flight System (cFS) Bundle Protocol Application (BPNode)

## Introduction

The cFS Bundle Protocol Application (BPNode) is a core Flight System (cFS) application that integrates the Bundle Protocol (BP) library ([BPLib](https://github.com/nasa/bplib)) with cFS to add RFC-9171 Bundle Protocol services to embedded space flight systems.

With BPNode, cFS can participate in a Delay/Disruption Tolerant Network (DTN) as a DTN Node. cFS BPNode communicates with other DTN nodes via BP. BPNode provides two convergence layers for sending and receiving bundles: UDP and the cFE SB.

## Software Required

cFS Framework (cFE, OSAL, PSP)   
An integrated bundle including the cFE, OSAL, and PSP can be obtained at https://github.com/nasa/cfs

Node testing can be done using the [DTN Test Tools](https://github.com/nasa/dtn-tools/) 
either as Python scrips on the command line or in OpenC3 COSMOS using the provided 
[COSMOS definitions](https://github.com/nasa/bp/tree/main/cosmos).
## Experimental signed transfer keys

Configure the native cFS architecture build with both
`-DBPNODE_ENABLE_FIVE_NODE_DEMO=ON` and `-DBPNODE_PQ=ON`.
Rebuild and stage the BPNode module in the private mission. The ordinary pre-shared key profile remains the default.
Set `BPNODE_DEMO_PQ=1` and `BPNODE_DEMO_SECURITY_PROFILE=experimental-combined` for BPK1. Unset the variable to disable it.
Even a value of `0` selects the experimental profile. Use OpenSSL 3.5
with ML-KEM-768 and ML-DSA-65 available.

Use a fresh private working directory per endpoint and transfer. Provision
the same random 16-byte binary `session` on both ends. Give the source
`sign.pem` and the recipient's `kem.pub`. Give the sink `kem.pem` and the
sender's `sign.pub`. Authenticate the public keys out of band. The source
sends one signed package before encrypted data. Relays need no private keys.

Preserve `pq.source` as a secret. It contains the traffic keys as well as
the package. The sink saves `pq.package` and revalidates it on restart.
Both endpoints check the saved signature, session and current key identities
before reuse. If a check fails, restore the original trusted inputs or start
a fresh transfer in new directories. Protect local state against modification.
The signature covers the transmitted header and ciphertext only.

See the [five-node qualification guide](https://github.com/banderson777/bpsec-bplib-integration/blob/main/docs/alma10-pq.md)
for the wire format, cross-language probes, fault injection and timing results.
This is a lab profile with manually provisioned trust anchors.
