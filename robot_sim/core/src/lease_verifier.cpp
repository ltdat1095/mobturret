#include "mobturret/lease_verifier.hpp"

#include <nlohmann/json.hpp>

#include <openssl/bio.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <chrono>
#include <cstdint>
#include <vector>

namespace mobturret {
namespace {

using json = nlohmann::json;

std::vector<uint8_t> base64url_decode(const std::string& in) {
  std::string s = in;
  for (char& c : s) {
    if (c == '-') c = '+';
    else if (c == '_') c = '/';
  }
  while (s.size() % 4 != 0) s.push_back('=');
  std::vector<uint8_t> out;
  out.reserve(s.size() / 4 * 3);
  int val = 0, bits = -8;
  for (unsigned char c : s) {
    if (c == '=') break;
    int v;
    if (c >= 'A' && c <= 'Z') v = c - 'A';
    else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
    else if (c >= '0' && c <= '9') v = c - '0' + 52;
    else if (c == '+') v = 62;
    else if (c == '/') v = 63;
    else continue;
    val = (val << 6) + v;
    bits += 6;
    if (bits >= 0) {
      out.push_back(static_cast<uint8_t>((val >> bits) & 0xFF));
      bits -= 8;
    }
  }
  return out;
}

std::string base64url_encode(const uint8_t* data, size_t len) {
  static const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string out;
  size_t i = 0;
  while (i + 2 < len) {
    uint32_t v = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
    out.push_back(tbl[(v >> 18) & 63]);
    out.push_back(tbl[(v >> 12) & 63]);
    out.push_back(tbl[(v >> 6) & 63]);
    out.push_back(tbl[v & 63]);
    i += 3;
  }
  if (i < len) {
    uint32_t v = data[i] << 16;
    bool two = (i + 1 < len);
    if (two) v |= data[i + 1] << 8;
    out.push_back(tbl[(v >> 18) & 63]);
    out.push_back(tbl[(v >> 12) & 63]);
    if (two) out.push_back(tbl[(v >> 6) & 63]);
  }
  return out;
}

// Loads a P-256 public key from a PEM file (public key or certificate).
EVP_PKEY* load_public_key(const std::string& pem) {
  BIO* bio = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
  if (!bio) return nullptr;
  EVP_PKEY* key = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
  if (!key) {
    BIO_free(bio);
    bio = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
    if (!bio) return nullptr;
    X509* cert = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    if (!cert) return nullptr;
    key = X509_get_pubkey(cert);
    X509_free(cert);
  } else {
    BIO_free(bio);
  }
  return key;
}

// JWT signatures are raw r||s; OpenSSL wants DER.
ECDSA_SIG* raw_to_der(const uint8_t* raw, size_t len) {
  if (len != 64) return nullptr;
  BIGNUM* r = BN_bin2bn(raw, 32, nullptr);
  BIGNUM* s = BN_bin2bn(raw + 32, 32, nullptr);
  if (!r || !s) {
    BN_free(r);
    BN_free(s);
    return nullptr;
  }
  ECDSA_SIG* sig = ECDSA_SIG_new();
  if (!sig || ECDSA_SIG_set0(sig, r, s) != 1) {
    BN_free(r);
    BN_free(s);
    ECDSA_SIG_free(sig);
    return nullptr;
  }
  return sig;
}

}  // namespace

LeaseVerifier::LeaseVerifier(const std::string& issuer_pubkey_pem) : pem_(issuer_pubkey_pem) {
  if (pem_.empty()) return;
  EVP_PKEY* key = load_public_key(pem_);
  if (!key) return;
  if (EVP_PKEY_base_id(key) == EVP_PKEY_EC) {
    // Only P-256 is accepted (ES256).
    const EC_KEY* ec = EVP_PKEY_get0_EC_KEY(key);
    if (ec && EC_GROUP_get_curve_name(EC_KEY_get0_group(ec)) == NID_X9_62_prime256v1) usable_ = true;
  }
  EVP_PKEY_free(key);
}

bool LeaseVerifier::verify(const std::string& jwt, Lease& out, std::string& error) const {
  if (!usable_) {
    error = "no trusted issuer key";
    return false;
  }
  size_t p1 = jwt.find('.');
  size_t p2 = (p1 == std::string::npos) ? std::string::npos : jwt.find('.', p1 + 1);
  if (p1 == std::string::npos || p2 == std::string::npos || jwt.find('.', p2 + 1) != std::string::npos) {
    error = "malformed token";
    return false;
  }
  const std::string header_b64 = jwt.substr(0, p1);
  const std::string payload_b64 = jwt.substr(p1 + 1, p2 - p1 - 1);
  const std::string sig_b64 = jwt.substr(p2 + 1);

  json header, claims;
  try {
    header = json::parse(base64url_decode(header_b64));
    claims = json::parse(base64url_decode(payload_b64));
  } catch (const std::exception& e) {
    error = std::string("malformed token: ") + e.what();
    return false;
  }
  if (header.value("alg", "") != "ES256") {
    error = "alg must be ES256";
    return false;
  }
  if (!claims.is_object() || !claims.contains("robot_id") || !claims.contains("controller") ||
      !claims.contains("iss") || !claims.contains("exp") || !claims.contains("seq")) {
    error = "lease: missing claims";
    return false;
  }

  // Signature over "header.payload".
  const std::string signing_input = header_b64 + "." + payload_b64;
  const std::vector<uint8_t> sig_raw = base64url_decode(sig_b64);
  ECDSA_SIG* sig = raw_to_der(sig_raw.data(), sig_raw.size());
  if (!sig) {
    error = "bad signature encoding";
    return false;
  }
  EVP_PKEY* key = load_public_key(pem_);
  if (!key) {
    ECDSA_SIG_free(sig);
    error = "no trusted issuer key";
    return false;
  }
  EVP_MD_CTX* mdctx = EVP_MD_CTX_new();
  bool ok = false;
  if (mdctx) {
    if (EVP_DigestVerifyInit(mdctx, nullptr, EVP_sha256(), nullptr, key) == 1) {
      // EVP_DigestVerify wants the DER signature.
      unsigned char* der = nullptr;
      int der_len = i2d_ECDSA_SIG(sig, &der);
      if (der_len > 0 && der) {
        ok = EVP_DigestVerify(mdctx, der, der_len,
                              reinterpret_cast<const unsigned char*>(signing_input.data()),
                              signing_input.size()) == 1;
        OPENSSL_free(der);
      }
    }
    EVP_MD_CTX_free(mdctx);
  }
  ECDSA_SIG_free(sig);
  EVP_PKEY_free(key);
  if (!ok) {
    error = "bad lease signature";
    return false;
  }

  out.robot_id = claims.value("robot_id", "");
  out.controller = claims.value("controller", "");
  out.issuer = claims.value("iss", "");
  out.exp_ms = claims.value("exp", int64_t{0}) * 1000;
  out.seq = claims.value("seq", int64_t{0});
  if (out.exp_ms <= 0 || out.seq <= 0 || out.robot_id.empty() || out.controller.empty()) {
    error = "lease: incomplete claims";
    return false;
  }
  return true;
}

}  // namespace mobturret
