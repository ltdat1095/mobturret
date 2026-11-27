#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>

#include "config.hpp"

using robot_sim::control_plane_config;
using robot_sim::is_tls_url;
using robot_sim::Options;

namespace {

const char* kId = "a1b2c3d4-0000-4000-8000-00000000000a";
const char* kEnv[] = {"ROBOT_ID",     "BROKER_URL",     "MQTT_USERNAME", "MQTT_PASSWORD", "MQTT_CA_FILE",
                      "MQTT_CERT_FILE", "MQTT_KEY_FILE", "TELEMETRY_HZ",  "SLEW_CDEG_S",   "FAULTS",
                      "LOG_LEVEL"};

class Config : public ::testing::Test {
 protected:
  void SetUp() override {
    for (const char* e : kEnv) unsetenv(e);
    ca_ = file("ca.pem");
    cert_ = file("robot.crt");
    key_ = file("robot.key");
  }
  void TearDown() override {
    for (const char* e : kEnv) unsetenv(e);
  }

  static std::string file(const std::string& name) {
    const std::string path = ::testing::TempDir() + "robot_sim_config_" + name;
    std::ofstream(path) << "-----BEGIN PLACEHOLDER-----\n";
    return path;
  }

  // Parses a command line (without program name) the way main() does.
  static Options parse(const std::string& args) {
    CLI::App app;
    Options o;
    robot_sim::add_options(app, o);
    app.parse(args, false);
    return o;
  }

  static Options tls(const std::string& url = "ssl://broker:8883") {
    Options o;
    o.robot_id = kId;
    o.broker = url;
    return o;
  }

  std::string ca_, cert_, key_;
};

}  // namespace

TEST_F(Config, TlsUrlDetection) {
  EXPECT_TRUE(is_tls_url("ssl://abc-ats.iot.ap-southeast-1.amazonaws.com:8883"));
  EXPECT_TRUE(is_tls_url("mqtts://broker:8883"));
  EXPECT_FALSE(is_tls_url("tcp://localhost:1883"));
  EXPECT_FALSE(is_tls_url("mqtt://localhost:1883"));
  EXPECT_FALSE(is_tls_url("localhost:1883"));
  EXPECT_FALSE(is_tls_url("tcp://ssl:1883"));
}

TEST_F(Config, MqttsIsRewrittenToSsl) {
  Options o = tls("mqtts://broker:8883");
  EXPECT_EQ(control_plane_config(o).broker_url, "ssl://broker:8883");
  o.broker = "ssl://broker:8883";
  EXPECT_EQ(control_plane_config(o).broker_url, "ssl://broker:8883");
}

TEST_F(Config, EnvIsUsedWhenNoFlag) {
  setenv("ROBOT_ID", kId, 1);
  setenv("BROKER_URL", "ssl://env-broker:8883", 1);
  setenv("MQTT_CA_FILE", "/env/ca.pem", 1);
  setenv("MQTT_CERT_FILE", "/env/robot.crt", 1);
  setenv("MQTT_KEY_FILE", "/env/robot.key", 1);
  const Options o = parse("");
  EXPECT_EQ(o.robot_id, kId);
  EXPECT_EQ(o.broker, "ssl://env-broker:8883");
  EXPECT_EQ(o.ca_file, "/env/ca.pem");
  EXPECT_EQ(o.cert_file, "/env/robot.crt");
  EXPECT_EQ(o.key_file, "/env/robot.key");
}

TEST_F(Config, FlagsOverrideEnv) {
  setenv("ROBOT_ID", "a1b2c3d4-0000-4000-8000-0000000000ff", 1);
  setenv("BROKER_URL", "ssl://env-broker:8883", 1);
  setenv("MQTT_CA_FILE", "/env/ca.pem", 1);
  setenv("MQTT_CERT_FILE", "/env/robot.crt", 1);
  setenv("MQTT_KEY_FILE", "/env/robot.key", 1);
  const Options o = parse(std::string("--robot-id ") + kId +
                          " --broker mqtts://flag-broker:8883 --ca /f/ca.pem --cert /f/r.crt --key /f/r.key");
  EXPECT_EQ(o.robot_id, kId);
  EXPECT_EQ(o.broker, "mqtts://flag-broker:8883");
  EXPECT_EQ(o.ca_file, "/f/ca.pem");
  EXPECT_EQ(o.cert_file, "/f/r.crt");
  EXPECT_EQ(o.key_file, "/f/r.key");
}

TEST_F(Config, DefaultsArePlainTcp) {
  setenv("ROBOT_ID", kId, 1);
  const Options o = parse("");
  EXPECT_EQ(o.broker, "tcp://localhost:1883");
  EXPECT_TRUE(o.ca_file.empty());
  EXPECT_TRUE(o.cert_file.empty());
  EXPECT_TRUE(o.key_file.empty());
}

TEST_F(Config, PlainTcpKeepsUsernamePassword) {
  Options o = tls("tcp://mosquitto:1883");
  o.password = "pw";
  auto c = control_plane_config(o);
  EXPECT_EQ(c.broker_url, "tcp://mosquitto:1883");
  EXPECT_EQ(c.robot_id, kId);
  EXPECT_EQ(c.username, kId);  // default
  EXPECT_EQ(c.password, "pw");
  EXPECT_TRUE(c.ca_file.empty() && c.cert_file.empty() && c.key_file.empty());
  o.username = "other";
  EXPECT_EQ(control_plane_config(o).username, "other");
}

TEST_F(Config, ClientCertSendsNoUsernamePassword) {
  Options o = tls();
  o.username = "u";
  o.password = "pw";
  o.ca_file = ca_;
  o.cert_file = cert_;
  o.key_file = key_;
  auto c = control_plane_config(o);
  EXPECT_EQ(c.robot_id, kId);  // = MQTT client id = IoT thing name
  EXPECT_TRUE(c.username.empty());
  EXPECT_TRUE(c.password.empty());
  EXPECT_EQ(c.ca_file, ca_);
  EXPECT_EQ(c.cert_file, cert_);
  EXPECT_EQ(c.key_file, key_);
}

TEST_F(Config, TlsWithoutCaUsesSystemStore) {
  Options o = tls();
  o.cert_file = cert_;
  o.key_file = key_;
  EXPECT_TRUE(control_plane_config(o).ca_file.empty());
}

TEST_F(Config, TlsWithoutClientCertKeepsPassword) {
  Options o = tls();
  o.ca_file = ca_;
  o.password = "pw";
  auto c = control_plane_config(o);
  EXPECT_EQ(c.username, kId);
  EXPECT_EQ(c.password, "pw");
}

TEST_F(Config, CertWithoutKeyIsAnError) {
  Options o = tls();
  o.cert_file = cert_;
  EXPECT_THROW(control_plane_config(o), std::invalid_argument);
  o.cert_file.clear();
  o.key_file = key_;
  EXPECT_THROW(control_plane_config(o), std::invalid_argument);
}

TEST_F(Config, TlsFilesNeedTlsUrl) {
  for (auto field : {&Options::ca_file, &Options::cert_file, &Options::key_file}) {
    Options o = tls("tcp://mosquitto:1883");
    o.*field = ca_;
    EXPECT_THROW(control_plane_config(o), std::invalid_argument);
  }
}

TEST_F(Config, UnreadableFilesAreErrorsNamingThePath) {
  const std::string missing = ::testing::TempDir() + "robot_sim_config_missing.pem";
  const std::string empty = ::testing::TempDir() + "robot_sim_config_empty.pem";
  std::ofstream{empty};
  for (const std::string& bad : {missing, empty}) {
    for (auto field : {&Options::ca_file, &Options::cert_file, &Options::key_file}) {
      Options o = tls();
      o.ca_file = ca_;
      o.cert_file = cert_;
      o.key_file = key_;
      o.*field = bad;
      try {
        control_plane_config(o);
        ADD_FAILURE() << "no error for " << bad;
      } catch (const std::invalid_argument& e) {
        EXPECT_NE(std::string(e.what()).find(bad), std::string::npos) << e.what();
      }
    }
  }
}
