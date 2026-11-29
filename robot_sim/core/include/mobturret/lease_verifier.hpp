// LeaseVerifier checks the controller lease (design.md §3.3, ARENA.md §5)
// that the authority signs ES256.
//
// The robot verifies the signature locally against its trusted issuer key,
// so a lost link or an expired cloud session does not stop the robot from
// deciding on its own: it simply drops to SAFE when the lease expires.
#pragma once

#include <cstdint>
#include <string>

namespace mobturret {

class LeaseVerifier {
 public:
  // Loads the issuer's P-256 public key from a PEM file (SubjectPublicKeyInfo
  // or a certificate). An empty path or an unreadable file leaves the
  // verifier unusable: every verify then fails.
  explicit LeaseVerifier(const std::string& issuer_pubkey_pem);

  struct Lease {
    std::string robot_id;
    std::string controller;
    std::string issuer;
    int64_t exp_ms = 0;  // expiry, milliseconds since the epoch
    int64_t seq = 0;     // monotonic lease counter
  };

  // Verifies the compact JWS: signature (ES256 / P-256 / SHA-256), alg,
  // expiry and the required claims. On success returns true and fills
  // `out`; on failure returns false and sets `error` to a short reason.
  bool verify(const std::string& jwt, Lease& out, std::string& error) const;

  // True when the verifier has a usable issuer key.
  bool usable() const { return usable_; }

 private:
  bool usable_ = false;
  std::string pem_;
};

}  // namespace mobturret
