#include "crypto.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstring>

namespace sos::crypto {

bool Sha1(const uint8_t* data, size_t size, uint8_t (&digest)[20]) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA1_ALGORITHM, nullptr, 0))) {
        return false;
    }
    const NTSTATUS status = BCryptHash(algorithm, nullptr, 0, const_cast<PUCHAR>(data), ULONG(size), digest, 20);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return BCRYPT_SUCCESS(status);
}

bool Sha256(const uint8_t* data, size_t size, uint8_t (&digest)[32]) {
    return BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(data), ULONG(size),
                                     digest, 32));
}

bool HmacSha256(const uint8_t* key, size_t key_size, const uint8_t* data, size_t size, uint8_t (&digest)[32]) {
    return BCRYPT_SUCCESS(BCryptHash(BCRYPT_HMAC_SHA256_ALG_HANDLE, const_cast<PUCHAR>(key), ULONG(key_size),
                                     const_cast<PUCHAR>(data), ULONG(size), digest, 32));
}

struct Sha256Stream::Impl {
    BCRYPT_HASH_HANDLE hash = nullptr;
};

Sha256Stream::Sha256Stream() : impl_(new Impl) {
    if (!BCRYPT_SUCCESS(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &impl_->hash, nullptr, 0, nullptr, 0, 0))) {
        impl_->hash = nullptr;
    }
}

Sha256Stream::~Sha256Stream() {
    if (impl_->hash) {
        BCryptDestroyHash(impl_->hash);
    }
}

bool Sha256Stream::Update(const void* data, size_t size) {
    return impl_->hash && BCRYPT_SUCCESS(BCryptHashData(impl_->hash, static_cast<PUCHAR>(const_cast<void*>(data)),
                                                       ULONG(size), 0));
}

bool Sha256Stream::Finish(uint8_t (&digest)[32]) {
    return impl_->hash && BCRYPT_SUCCESS(BCryptFinishHash(impl_->hash, digest, sizeof(digest), 0));
}

struct AesKey::Impl {
    BCRYPT_KEY_HANDLE handle = nullptr;
};

AesKey::AesKey() : impl_(new Impl) {}

AesKey::~AesKey() {
    if (impl_->handle) {
        BCryptDestroyKey(impl_->handle);
    }
}

bool AesKey::Init(AesMode mode, const uint8_t* key) {
    BCRYPT_ALG_HANDLE algorithm = mode == AesMode::kEcb ? BCRYPT_AES_ECB_ALG_HANDLE : BCRYPT_AES_CBC_ALG_HANDLE;
    return BCRYPT_SUCCESS(
        BCryptGenerateSymmetricKey(algorithm, &impl_->handle, nullptr, 0, const_cast<PUCHAR>(key), 16, 0));
}

bool AesKey::Encrypt(uint8_t* data, size_t size, uint8_t* iv) {
    ULONG done = 0;
    return impl_->handle && BCRYPT_SUCCESS(BCryptEncrypt(impl_->handle, data, ULONG(size), nullptr, iv, iv ? 16 : 0,
                                                         data, ULONG(size), &done, 0));
}

bool AesKey::Decrypt(uint8_t* data, size_t size, uint8_t* iv) {
    ULONG done = 0;
    return impl_->handle && BCRYPT_SUCCESS(BCryptDecrypt(impl_->handle, data, ULONG(size), nullptr, iv, iv ? 16 : 0,
                                                         data, ULONG(size), &done, 0));
}

bool RsaDecryptPkcs1(const uint8_t* modulus, const uint8_t* prime1, const uint8_t* prime2, const uint8_t* cipher,
                     std::vector<uint8_t>& message) {
    static constexpr uint8_t kPublicExponent[] = {0x01, 0x00, 0x01};
    std::vector<uint8_t> blob(sizeof(BCRYPT_RSAKEY_BLOB) + sizeof(kPublicExponent) + 256 + 128 + 128);
    auto* header = reinterpret_cast<BCRYPT_RSAKEY_BLOB*>(blob.data());
    header->Magic = BCRYPT_RSAPRIVATE_MAGIC;
    header->BitLength = 2048;
    header->cbPublicExp = sizeof(kPublicExponent);
    header->cbModulus = 256;
    header->cbPrime1 = header->cbPrime2 = 128;
    uint8_t* at = blob.data() + sizeof(BCRYPT_RSAKEY_BLOB);
    at = std::copy_n(kPublicExponent, sizeof(kPublicExponent), at);
    at = std::copy_n(modulus, 256, at);
    at = std::copy_n(prime1, 128, at);
    std::copy_n(prime2, 128, at);

    BCRYPT_KEY_HANDLE key = nullptr;
    if (!BCRYPT_SUCCESS(BCryptImportKeyPair(BCRYPT_RSA_ALG_HANDLE, nullptr, BCRYPT_RSAPRIVATE_BLOB, &key, blob.data(),
                                            ULONG(blob.size()), 0))) {
        return false;
    }
    uint8_t plain[256];
    ULONG length = 0;
    const NTSTATUS status = BCryptDecrypt(key, const_cast<PUCHAR>(cipher), 256, nullptr, nullptr, 0, plain,
                                          sizeof(plain), &length, BCRYPT_PAD_PKCS1);
    BCryptDestroyKey(key);
    if (!BCRYPT_SUCCESS(status)) {
        return false;
    }
    message.assign(plain, plain + length);
    return true;
}

#ifndef BCRYPT_ECDH_ALGORITHM
#define BCRYPT_ECDH_ALGORITHM L"ECDH"
#endif
#ifndef BCRYPT_ECC_CURVE_25519
#define BCRYPT_ECC_CURVE_25519 L"curve25519"
#endif
#ifndef BCRYPT_ECC_CURVE_NAME
#define BCRYPT_ECC_CURVE_NAME L"ECCCurveName"
#endif
#ifndef BCRYPT_KDF_RAW_SECRET
#define BCRYPT_KDF_RAW_SECRET L"TRUNCATE"
#endif

struct AeadKey::Impl {
    BCRYPT_KEY_HANDLE handle = nullptr;

    bool Run(bool seal, const uint8_t (&nonce)[12], const uint8_t* aad, size_t aad_size, const uint8_t* in, size_t size,
             uint8_t* out, uint8_t* tag) {
        if (!handle || size > 0x7FFFFFF0u) {
            return false;
        }
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
        BCRYPT_INIT_AUTH_MODE_INFO(info);
        info.pbNonce = const_cast<PUCHAR>(nonce);
        info.cbNonce = 12;
        info.pbAuthData = const_cast<PUCHAR>(aad);
        info.cbAuthData = ULONG(aad_size);
        info.pbTag = tag;
        info.cbTag = ULONG(kTagBytes);
        ULONG done = 0;
        const NTSTATUS status =
            seal ? BCryptEncrypt(handle, const_cast<PUCHAR>(in), ULONG(size), &info, nullptr, 0, out, ULONG(size), &done, 0)
                 : BCryptDecrypt(handle, const_cast<PUCHAR>(in), ULONG(size), &info, nullptr, 0, out, ULONG(size), &done, 0);
        return BCRYPT_SUCCESS(status) && done == size;
    }
    static constexpr size_t kTagBytes = AeadKey::kTagBytes;
};

AeadKey::AeadKey() : impl_(new Impl) {}

AeadKey::~AeadKey() {
    if (impl_->handle) {
        BCryptDestroyKey(impl_->handle);
    }
}

bool AeadKey::Init(const uint8_t (&key)[32]) {
    if (impl_->handle) {
        BCryptDestroyKey(impl_->handle);
        impl_->handle = nullptr;
    }
    return BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(BCRYPT_AES_GCM_ALG_HANDLE, &impl_->handle, nullptr, 0,
                                                     const_cast<PUCHAR>(key), 32, 0));
}

bool AeadKey::Seal(const uint8_t (&nonce)[12], const uint8_t* aad, size_t aad_size, const uint8_t* plain, size_t size,
                   uint8_t* out) {
    return impl_->Run(true, nonce, aad, aad_size, plain, size, out, out + size);
}

bool AeadKey::Open(const uint8_t (&nonce)[12], const uint8_t* aad, size_t aad_size, const uint8_t* sealed, size_t size,
                   uint8_t* out) {
    if (size < kTagBytes) {
        return false;
    }
    uint8_t tag[kTagBytes];
    std::memcpy(tag, sealed + size - kTagBytes, kTagBytes);
    return impl_->Run(false, nonce, aad, aad_size, sealed, size - kTagBytes, out, tag);
}

// CNG takes and gives curve25519 keys in RFC 7748 order, but it does not clamp an imported scalar and its raw secret
// comes out byte-reversed.
struct X25519Key::Impl {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    uint8_t public_key[32] = {};

    bool Open() {
        if (algorithm) {
            return true;
        }
        if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_ECDH_ALGORITHM, nullptr, 0))) {
            algorithm = nullptr;
            return false;
        }
        return BCRYPT_SUCCESS(BCryptSetProperty(algorithm, BCRYPT_ECC_CURVE_NAME, PUCHAR(BCRYPT_ECC_CURVE_25519),
                                                ULONG(sizeof(BCRYPT_ECC_CURVE_25519)), 0));
    }
    void Drop() {
        if (key) {
            BCryptDestroyKey(key);
            key = nullptr;
        }
    }
    bool ReadPublic() {
        uint8_t blob[sizeof(BCRYPT_ECCKEY_BLOB) + 64];
        ULONG size = 0;
        if (!BCRYPT_SUCCESS(BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob, sizeof(blob), &size, 0)) ||
            size < sizeof(BCRYPT_ECCKEY_BLOB) + 32 || reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(blob)->cbKey != 32) {
            return false;
        }
        std::copy_n(blob + sizeof(BCRYPT_ECCKEY_BLOB), 32, public_key);
        return true;
    }
};

X25519Key::X25519Key() : impl_(new Impl) {}

X25519Key::~X25519Key() {
    impl_->Drop();
    if (impl_->algorithm) {
        BCryptCloseAlgorithmProvider(impl_->algorithm, 0);
    }
}

bool X25519Key::Generate() {
    impl_->Drop();
    if (!impl_->Open() || !BCRYPT_SUCCESS(BCryptGenerateKeyPair(impl_->algorithm, &impl_->key, 255, 0)) ||
        !BCRYPT_SUCCESS(BCryptFinalizeKeyPair(impl_->key, 0))) {
        impl_->Drop();
        return false;
    }
    return impl_->ReadPublic();
}

bool X25519Key::SetPrivate(const uint8_t (&scalar)[32]) {
    impl_->Drop();
    if (!impl_->Open()) {
        return false;
    }
    uint8_t blob[sizeof(BCRYPT_ECCKEY_BLOB) + 96] = {};
    auto* header = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(blob);
    header->dwMagic = BCRYPT_ECDH_PRIVATE_GENERIC_MAGIC;
    header->cbKey = 32;
    uint8_t clamped[32];
    std::copy_n(scalar, 32, clamped);
    clamped[0] &= 248;
    clamped[31] = uint8_t((clamped[31] & 127) | 64);
    std::copy_n(clamped, 32, blob + sizeof(BCRYPT_ECCKEY_BLOB) + 64);
    SecureZeroMemory(clamped, sizeof(clamped));
    if (!BCRYPT_SUCCESS(BCryptImportKeyPair(impl_->algorithm, nullptr, BCRYPT_ECCPRIVATE_BLOB, &impl_->key, blob,
                                            ULONG(sizeof(blob)), BCRYPT_NO_KEY_VALIDATION))) {
        impl_->key = nullptr;
        return false;
    }
    return impl_->ReadPublic();
}

const uint8_t (&X25519Key::public_key() const)[32] { return impl_->public_key; }

bool X25519Key::Agree(const uint8_t (&peer)[32], uint8_t (&secret)[32]) const {
    if (!impl_->key) {
        return false;
    }
    uint8_t blob[sizeof(BCRYPT_ECCKEY_BLOB) + 64] = {};
    auto* header = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(blob);
    header->dwMagic = BCRYPT_ECDH_PUBLIC_GENERIC_MAGIC;
    header->cbKey = 32;
    std::copy_n(peer, 32, blob + sizeof(BCRYPT_ECCKEY_BLOB));
    BCRYPT_KEY_HANDLE other = nullptr;
    if (!BCRYPT_SUCCESS(BCryptImportKeyPair(impl_->algorithm, nullptr, BCRYPT_ECCPUBLIC_BLOB, &other, blob,
                                            ULONG(sizeof(blob)), 0))) {
        return false;
    }
    BCRYPT_SECRET_HANDLE agreed = nullptr;
    ULONG size = 0;
    const bool ok = BCRYPT_SUCCESS(BCryptSecretAgreement(impl_->key, other, &agreed, 0)) &&
                    BCRYPT_SUCCESS(BCryptDeriveKey(agreed, BCRYPT_KDF_RAW_SECRET, nullptr, secret, 32, &size, 0)) &&
                    size == 32;
    if (agreed) {
        BCryptDestroySecret(agreed);
    }
    BCryptDestroyKey(other);
    std::reverse(secret, secret + 32);
    uint8_t zero = 0;
    for (uint8_t byte : secret) {
        zero |= byte;
    }
    return ok && zero != 0;
}

} // namespace sos::crypto
