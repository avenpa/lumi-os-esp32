// Host test of main/ota_verify.cc (PSA Crypto: tf-psa-crypto or mbedtls 3.6+ built for the host).
// Usage: test_ota <app.bin> <valid sig b64 for main/ota_key.h> <valid sig b64 by another key>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>
using namespace lumi;
static int fails = 0;
#define CHECK(c) do { if (c) printf("PASS %s\n", #c); else { printf("FAIL %s\n", #c); ++fails; } } while (0)
static bool run(const std::vector<char>& img, const std::string& sig, size_t chunk = 4096) {
  OtaSigVerifier v;
  for (size_t i = 0; i < img.size(); i += chunk) v.Update(img.data() + i, std::min(chunk, img.size() - i));
  return v.Finish(sig);
}
int main(int, char** argv) {
  std::ifstream f(argv[1], std::ios::binary);
  std::vector<char> img((std::istreambuf_iterator<char>(f)), {});
  std::string sig = argv[2], other = argv[3];
  CHECK(img.size() > 1000);
  CHECK(run(img, sig));
  CHECK(run(img, sig, 7));
  auto t = img; t[t.size() / 2] ^= 1;
  CHECK(!run(t, sig));
  t = img; t.pop_back();
  CHECK(!run(t, sig));
  t = img; t.push_back(0);
  CHECK(!run(t, sig));
  CHECK(!run(img, other));
  CHECK(!run(img, ""));
  CHECK(!run(img, "!!!notbase64"));
  CHECK(!run(img, "MAA="));
  { auto s = sig; s[10] = s[10] == 'A' ? 'B' : 'A'; CHECK(!run(img, s)); }
  // host rule
  CHECK(OtaSignatureRequired("https://device.avenpa.com/xiaozhi/ota/"));
  CHECK(OtaSignatureRequired("https://ai.avenpa.com:443/x"));
  CHECK(OtaSignatureRequired("http://AVENPA.com./ota"));
  CHECK(OtaSignatureRequired("https://avenpa.com"));
  CHECK(!OtaSignatureRequired("https://evilavenpa.com/ota"));
  CHECK(!OtaSignatureRequired("https://avenpa.com.evil.test/ota"));
  CHECK(!OtaSignatureRequired("https://avenpa.com@evil.test/ota"));
  CHECK(OtaSignatureRequired("https://evil.test@ai.avenpa.com/ota"));
  CHECK(!OtaSignatureRequired("https://evil.test/avenpa.com"));
  CHECK(!OtaSignatureRequired("https://evil.test/?h=ai.avenpa.com"));
  CHECK(!OtaSignatureRequired("http://192.168.1.5:8080/ota"));
  CHECK(!OtaSignatureRequired("https://[::1]/ota"));
  CHECK(!OtaSignatureRequired(""));
  CHECK(OtaUrlIsHttps("HTTPS://a.b/c"));
  CHECK(!OtaUrlIsHttps("http://a.b/c"));
  printf("%s (%d failed)\n", fails ? "FAILED" : "ALL PASSED", fails);
  return fails != 0;
}
