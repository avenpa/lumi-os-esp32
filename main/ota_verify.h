#pragma once
// Signature check for firmware updates. Portable (PSA Crypto + std only) so it also builds on a host for tests.
//
// Signature = ECDSA P-256 over SHA-256 of the whole app.bin exactly as served, DER-encoded, base64 in the OTA answer
// ("firmware": {"version", "url", "sig"}). The public key is pinned in main/ota_key.h.
#include <cstddef>
#include <cstdint>
#include <string>

namespace lumi {

// True when updates MUST be signed: the OTA check URL's host is avenpa.com or a subdomain of it.
// Why only then: the board has no Secure Boot, so whoever controls the OTA answer controls the code it flashes. Our own
// servers sign every build, so for them an unsigned or http answer is treated as an attack. The owner can deliberately
// point the board at their own OTA server (Wi-Fi setup page), and a build of theirs is not signed by us, so for any other
// host unsigned updates keep working as before (a signature, if one is sent, is still checked).
bool OtaSignatureRequired(const std::string& check_url);

// Lower-case host of an http(s) URL ("" if it has none); drops userinfo, port, brackets and a trailing dot.
std::string OtaUrlHost(const std::string& url);

bool OtaUrlIsHttps(const std::string& url);

// Streaming check: Update() with every byte as written to flash, then Finish() with the base64 signature.
class OtaSigVerifier {
public:
    OtaSigVerifier();
    ~OtaSigVerifier();
    OtaSigVerifier(const OtaSigVerifier&) = delete;
    OtaSigVerifier& operator=(const OtaSigVerifier&) = delete;

    bool ok() const;  // false: the hash could not be started (treat as failure)
    void Update(const void* data, size_t len);
    // True only when the signature is valid for everything passed to Update(). Single use.
    bool Finish(const std::string& sig_base64);
    // Same, with an explicit public key (65-byte uncompressed P-256 point). Used by tests.
    bool Finish(const std::string& sig_base64, const uint8_t* pub, size_t pub_len);

private:
    struct Impl;
    Impl* impl_;
};

}  // namespace lumi
