// robot_sim flags / environment -> ControlPlaneConfig. Split from main()
// so the resolution rules are unit tested.
#pragma once

#include <cstdint>
#include <string>

#include <CLI/CLI.hpp>

#include "mobturret/control_plane.hpp"

namespace robot_sim {

struct Options {
  std::string robot_id, broker = "tcp://localhost:1883", username, password;
  std::string ca_file, cert_file, key_file;
  std::string faults, log_level = "info";
  double telemetry_hz = 2.0;
  int32_t slew = 3000;
  int ammo = 12;
};

// Registers every flag on `app`, each with its env fallback (flags win).
void add_options(CLI::App& app, Options& o);

// ssl://host:port or mqtts://host:port.
bool is_tls_url(const std::string& url);

// Validates the connection options and builds the control-plane config:
// - mqtts:// is rewritten to ssl:// (the only TLS scheme paho knows)
// - --ca / --cert / --key need a TLS URL; --cert and --key go together;
//   each given file must be readable
// - with a client cert, no username / password is sent (identity = cert)
// - otherwise username defaults to the robot id
// Throws std::invalid_argument with a message for the user.
mobturret::ControlPlaneConfig control_plane_config(const Options& o);

}  // namespace robot_sim
