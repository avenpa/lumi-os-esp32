#include "ota_verify.h"

#include <cctype>
#include <cstring>
#include <vector>

#include <psa/crypto.h>

#include "ota_key.h"

namespace lumi {

struct OtaSigVerifier::Impl {
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    bool started = false;
    bool failed = false;
};

static std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string OtaUrlHost(const std::string& url) {
    size_t scheme = url.find("://");
    if (scheme == std::string::npos) return "";
    size_t start = scheme + 3;
    size_t end = url.find_first_of("/?#", start);
    std::string auth = url.substr(start, end == std::string::npos ? std::string::npos : end - start);
    size_t at = auth.rfind('@');  // "https://avenpa.com@evil.test/": the host is what follows the last '@'
    if (at != std::string::npos) auth.erase(0, at + 1);
    if (!auth.empty() && auth[0] == '[') return "";  // IPv6 literal: never ours
    size_t colon = auth.find(':');
    if (colon != std::string::npos) auth.erase(colon);
    while (!auth.empty() && auth.back() == '.') auth.pop_back();
    return Lower(auth);
}

bool OtaUrlIsHttps(const std::string& url) {
    return url.size() > 8 && Lower(url.substr(0, 8)) == "https://";
}

bool OtaSignatureRequired(const std::string& check_url) {
    std::string h = OtaUrlHost(check_url);
    static const char kRoot[] = "avenpa.com";
    const size_t n = sizeof(kRoot) - 1;
    if (h == kRoot) return true;
    return h.size() > n + 1 && h.compare(h.size() - n, n, kRoot) == 0 && h[h.size() - n - 1] == '.';
}

static bool Base64Decode(const std::string& in, std::vector<uint8_t>& out) {
    int val = 0, bits = -8;
    size_t pad = 0;
    for (unsigned char c : in) {
        int d;
        if (c >= 'A' && c <= 'Z') d = c - 'A';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
        else if (c >= '0' && c <= '9') d = c - '0' + 52;
        else if (c == '+') d = 62;
        else if (c == '/') d = 63;
        else if (c == '=') { ++pad; continue; }
        else return false;
        if (pad) return false;  // data after padding
        val = (val << 6) | d;
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<uint8_t>((val >> bits) & 0xff));
            bits -= 8;
        }
    }
    return pad <= 2;
}

// DER SEQUENCE { INTEGER r, INTEGER s } -> 64 bytes r||s (big endian, fixed width), as PSA wants.
static bool ReadDerInt(const uint8_t*& p, const uint8_t* end, uint8_t* out32) {
    if (end - p < 2 || p[0] != 0x02) return false;
    size_t len = p[1];
    p += 2;
    if (len == 0 || len > 33 || static_cast<size_t>(end - p) < len) return false;
    if (p[0] & 0x80) return false;  // negative
    if (len > 1 && p[0] == 0 && !(p[1] & 0x80)) return false;  // not minimal
    const uint8_t* v = p;
    size_t vl = len;
    if (vl == 33) {
        if (v[0] != 0) return false;
        ++v;
        --vl;
    }
    memset(out32, 0, 32);
    memcpy(out32 + 32 - vl, v, vl);
    p += len;
    return true;
}

static bool DerToRaw(const std::vector<uint8_t>& der, uint8_t raw[64]) {
    const uint8_t* p = der.data();
    const uint8_t* end = p + der.size();
    if (der.size() < 8 || der.size() > 72 || p[0] != 0x30 || p[1] != der.size() - 2) return false;
    p += 2;
    if (!ReadDerInt(p, end, raw) || !ReadDerInt(p, end, raw + 32)) return false;
    return p == end;
}

OtaSigVerifier::OtaSigVerifier() : impl_(new Impl) {
    impl_->started = psa_crypto_init() == PSA_SUCCESS && psa_hash_setup(&impl_->op, PSA_ALG_SHA_256) == PSA_SUCCESS;
}

OtaSigVerifier::~OtaSigVerifier() {
    if (impl_->started) psa_hash_abort(&impl_->op);
    delete impl_;
}

bool OtaSigVerifier::ok() const { return impl_->started; }

void OtaSigVerifier::Update(const void* data, size_t len) {
    if (!impl_->started || impl_->failed) return;
    if (psa_hash_update(&impl_->op, static_cast<const uint8_t*>(data), len) != PSA_SUCCESS) impl_->failed = true;
}

bool OtaSigVerifier::Finish(const std::string& sig_base64) {
    return Finish(sig_base64, kOtaPublicKey, sizeof(kOtaPublicKey));
}

bool OtaSigVerifier::Finish(const std::string& sig_base64, const uint8_t* pub, size_t pub_len) {
    if (!impl_->started || impl_->failed) return false;
    impl_->started = false;  // the operation ends here either way
    uint8_t hash[PSA_HASH_LENGTH(PSA_ALG_SHA_256)];
    size_t hlen = 0;
    if (psa_hash_finish(&impl_->op, hash, sizeof(hash), &hlen) != PSA_SUCCESS || hlen != sizeof(hash)) {
        psa_hash_abort(&impl_->op);
        return false;
    }

    std::vector<uint8_t> der;
    uint8_t raw[64];
    if (!Base64Decode(sig_base64, der) || !DerToRaw(der, raw)) return false;

    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    mbedtls_svc_key_id_t key = MBEDTLS_SVC_KEY_ID_INIT;
    if (psa_import_key(&attr, pub, pub_len, &key) != PSA_SUCCESS) return false;
    psa_status_t st = psa_verify_hash(key, PSA_ALG_ECDSA(PSA_ALG_SHA_256), hash, sizeof(hash), raw, sizeof(raw));
    psa_destroy_key(key);
    return st == PSA_SUCCESS;
}

}  // namespace lumi
