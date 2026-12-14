/* BPK1 lab profile. Exactly one authenticated package per fresh session. */
#include "bpnode_pq.h"
#include <openssl/kdf.h>
#include <openssl/pem.h>
#include <string.h>

#define SIGNED_BYTES (88 + 1088)
#define PROPS "provider=fips,fips=yes"

/** Read a provisioned, unencrypted PEM of the required type. The caller frees a non-null result. */
static EVP_PKEY *load_key(const char *path, int private_key, const char *type)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    EVP_PKEY *key = private_key ? PEM_read_PrivateKey_ex(f, NULL, NULL, NULL, NULL, NULL)
                                : PEM_read_PUBKEY_ex(f, NULL, NULL, NULL, NULL, NULL);
    fclose(f);
    if (key && !EVP_PKEY_is_a(key, type)) { EVP_PKEY_free(key); return NULL; }
    return key;
}

/** Hash the DER SubjectPublicKeyInfo into 32 bytes. Return 1 on success, 0 on failure. */
static int fingerprint(EVP_PKEY *key, unsigned char *out)
{
    unsigned char *der = NULL;
    int n = i2d_PUBKEY(key, &der);
    int ok = n > 0 && EVP_Q_digest(NULL, "SHA256", PROPS, der, n, out, NULL);
    OPENSSL_free(der);
    return ok;
}

/** Expand a 32-byte shared secret and transcript salt with a distinct key label.
 * Return 1 only for exactly n bytes. The caller clears output on failure. */
static int derive(const unsigned char *secret, const unsigned char *salt,
                  const char *label, unsigned char *out, size_t n)
{
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_name(NULL, "HKDF", PROPS);
    size_t len = n;
    int ok = ctx && EVP_PKEY_derive_init(ctx) > 0 &&
             EVP_PKEY_CTX_set_hkdf_md(ctx, EVP_sha256()) > 0 &&
             EVP_PKEY_CTX_set1_hkdf_salt(ctx, salt, 32) > 0 &&
             EVP_PKEY_CTX_set1_hkdf_key(ctx, secret, 32) > 0 &&
             EVP_PKEY_CTX_add1_hkdf_info(ctx, (const unsigned char *)label, strlen(label)) > 0 &&
             EVP_PKEY_derive(ctx, out, &len) > 0 && len == n;
    EVP_PKEY_CTX_free(ctx);
    return ok;
}

/* Saved source traffic keys are local secrets. Before reopening, require
 * their package to be signed by the current sender for the current peer. */
static int check_packet(EVP_PKEY *sign, EVP_PKEY *kem, const unsigned char *session,
                        const unsigned char *packet)
{
    unsigned char header[88] = {'B','P','K','1',10,1,50,1};
    memcpy(header + 8, session, 16);
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    int ok = md && sign && kem && fingerprint(sign, header+24) && fingerprint(kem, header+56) &&
             !memcmp(header, packet, sizeof(header)) &&
             EVP_DigestVerifyInit_ex(md, NULL, NULL, NULL, PROPS, sign, NULL) > 0 &&
             EVP_DigestVerify(md, packet+SIGNED_BYTES, 3309, packet, SIGNED_BYTES) == 1;
    EVP_MD_CTX_free(md);
    return ok;
}

/** Use the source key pair and peer public key without exposing a new package. */
int BPNode_CheckSavedPackage(const unsigned char session[16], const unsigned char packet[PQ_SIZE])
{
    EVP_PKEY *sign = load_key("sign.pem", 1, "ML-DSA-65");
    EVP_PKEY *kem = load_key("kem.pub", 0, "ML-KEM-768");
    int ok = check_packet(sign, kem, session, packet);
    EVP_PKEY_free(sign);
    EVP_PKEY_free(kem);
    return ok ? 0 : -1;
}

/** Validate the signed header and ciphertext before sink decapsulation. Both roles
 * bind the same 1176-byte transcript to the HKDF salt. Never transmit the keys. */
int BPNode_Package(int source, const unsigned char session[16],
                   unsigned char packet[PQ_SIZE], unsigned char keys[96])
{
    unsigned char header[88] = {'B','P','K','1',10,1,50,1};
    unsigned char secret[32], salt[32];
    size_t ct = 1088, ss = sizeof(secret), sig = 3309;
    EVP_PKEY *sign = load_key(source ? "sign.pem" : "sign.pub", source, "ML-DSA-65");
    EVP_PKEY *kem = load_key(source ? "kem.pub" : "kem.pem", !source, "ML-KEM-768");
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    EVP_PKEY_CTX *ctx = kem ? EVP_PKEY_CTX_new_from_pkey(NULL, kem, PROPS) : NULL;
    int rc = -1;
    memcpy(header + 8, session, 16);
    if (!sign || !ctx || !md)
        goto done;
    if (source)
    {
        if (!fingerprint(sign, header+24) || !fingerprint(kem, header+56)) goto done;
        memcpy(packet, header, sizeof(header));
        if (EVP_PKEY_encapsulate_init(ctx, NULL) <= 0 ||
            EVP_PKEY_encapsulate(ctx, packet+88, &ct, secret, &ss) <= 0 || ct != 1088 ||
            EVP_DigestSignInit_ex(md, NULL, NULL, NULL, PROPS, sign, NULL) <= 0 ||
            EVP_DigestSign(md, packet+SIGNED_BYTES, &sig, packet, SIGNED_BYTES) <= 0 ||
            sig != 3309) goto done;
    }
    else
    {
        if (!check_packet(sign, kem, session, packet) ||
            EVP_PKEY_decapsulate_init(ctx, NULL) <= 0 ||
            EVP_PKEY_decapsulate(ctx, secret, &ss, packet+88, ct) <= 0) goto done;
    }
    if (ss == 32 && EVP_Q_digest(NULL, "SHA256", PROPS, packet, SIGNED_BYTES, salt, NULL) &&
        derive(secret, salt, "BPK1/AES-256-GCM", keys, 32) &&
        derive(secret, salt, "BPK1/HMAC-SHA-512", keys+32, 64)) rc = 0;
done:
    OPENSSL_cleanse(secret, sizeof(secret));
    if (rc) OPENSSL_cleanse(keys, 96);
    EVP_MD_CTX_free(md);
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(sign);
    EVP_PKEY_free(kem);
    return rc;
}
