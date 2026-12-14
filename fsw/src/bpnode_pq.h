#ifndef BPNODE_PQ_H
#define BPNODE_PQ_H
/** BPK1 wire bytes: fixed header, ML-KEM-768 ciphertext, ML-DSA-65 signature. */
#define PQ_SIZE (88 + 1088 + 3309)
/** Create (nonzero source) or verify and decapsulate (zero source) one BPK1
 * package for the fixed IPN 10.1 to 50.1 lab path. Provision the pinned PEM
 * files in a trusted working directory and enable the OpenSSL FIPS provider.
 * All buffers must be non-null, disjoint and at least the declared lengths.
 * The caller assigns a fresh 16-byte session per transfer and reuses it on retry.
 * On success return 0 with 32 AES bytes followed by 64 HMAC bytes. The caller
 * owns these secrets and must erase them after use. On failure return -1,
 * clear the keys and discard any partial packet. No buffer is retained. */
int BPNode_Package(int source, const unsigned char session[16],
                   unsigned char packet[PQ_SIZE], unsigned char keys[96]);
/** Recheck the signed packet against the current session and both pinned keys.
 * Return 0 for a match or -1 on any error. Both inputs are borrowed, non-null
 * and fixed length. The separately cached traffic keys are outside the signed
 * transcript. Protect the entire local state file against reads and writes. */
int BPNode_CheckSavedPackage(const unsigned char session[16], const unsigned char packet[PQ_SIZE]);
#endif
