// Package config loads the server configuration with Viper from an optional
// .env file plus environment variables (env vars win). Every key is
// documented in server/.env.example.
package config

import (
	"errors"
	"fmt"
	"os"
	"strings"
	"time"

	"github.com/spf13/viper"
)

type Config struct {
	Port      int
	LogLevel  string
	LogFormat string // console | json

	CORSAllowOrigins []string

	JWTPrivateKeyFile string
	JWTIssuer         string
	JWTTTL            time.Duration

	AWSRegion            string
	DynamoDBEndpoint     string // empty = real AWS
	DynamoDBCreateTables bool
	UsersTable           string
	TurretsTable         string

	MQTTBrokerURL string
	MQTTUsername  string
	MQTTPassword  string
	MQTTClientID  string

	// Used only by cmd/devinit and cmd/provision (dev Mosquitto credentials).
	MosquittoPasswdFile string
	MosquittoReloadCmd  string

	// Phase 2 (Lambda + IoT Core).
	// JWTPrivateKeySSMParam, if set, names an SSM SecureString holding the
	// PEM; it replaces JWTPrivateKeyFile.
	JWTPrivateKeySSMParam string
	// Publisher of desired documents: "mqtt" (Mosquitto) or "iot" (IoT Data
	// Plane, Lambda).
	Publisher       string
	IoTDataEndpoint string // https://<prefix>-ats.iot.<region>.amazonaws.com
	IoTRobotPolicy  string // cmd/provision --iot only

	// Real-time plane (design.md §3.3): the controller lease.
	RTCLeaseTTL    time.Duration
	RTCLeaseIssuer string // "cloud" (standalone) or "edge:<id>" (arena)

	// DevUI mounts the browser harness for the real-time plane (/dev/rtc).
	// Off by default: it is a development tool, not the product UI.
	DevUI bool

	// GameEnabled serves the arena rooms (/rooms, internal/game) and
	// consumes arena/referee/hit. On by default for the local / edge
	// server; cmd/lambda-api never enables it (rooms live on the edge).
	GameEnabled bool
}

var defaults = map[string]any{
	"PORT":                   8080,
	"LOG_LEVEL":              "info",
	"LOG_FORMAT":             "console",
	"CORS_ALLOW_ORIGINS":     "*",
	"JWT_PRIVATE_KEY_FILE":   "secrets/jwt_es256.pem",
	"JWT_ISSUER":             "mobturret-local",
	"JWT_TTL":                "24h",
	"AWS_REGION":             "us-east-1",
	"DYNAMODB_ENDPOINT":      "",
	"DYNAMODB_CREATE_TABLES": false,
	"USERS_TABLE":            "Users",
	"TURRETS_TABLE":          "Turrets",
	"MQTT_BROKER_URL":        "tcp://localhost:1883",
	"MQTT_USERNAME":          "mobturret-server",
	"MQTT_PASSWORD":          "",
	"MQTT_CLIENT_ID":         "mobturret-server",
	"MOSQUITTO_PASSWD_FILE":  "../docker/mosquitto/config/passwd",
	"MOSQUITTO_RELOAD_CMD":   "docker compose -f ../docker-compose.yml kill -s SIGHUP mosquitto",

	"JWT_PRIVATE_KEY_SSM_PARAM": "",
	"PUBLISHER":                 "mqtt",
	"IOT_DATA_ENDPOINT":         "",
	"IOT_ROBOT_POLICY":          "",

	// Real-time plane: the controller lease is short-lived and renewed over
	// the data channel (design.md §3.3).
	"RTC_LEASE_TTL":    "8s",
	"RTC_LEASE_ISSUER": "cloud",

	"DEV_UI": false,

	"GAME_ENABLED": true,
}

// Load reads envFile if it exists (a missing file is fine: in Docker and on
// Lambda everything comes from the environment).
func Load(envFile string) (Config, error) {
	v := viper.New()
	for k, d := range defaults {
		v.SetDefault(k, d)
	}
	v.AutomaticEnv()
	if envFile != "" {
		if _, err := os.Stat(envFile); err == nil {
			v.SetConfigFile(envFile)
			v.SetConfigType("env")
			if err := v.ReadInConfig(); err != nil {
				return Config{}, fmt.Errorf("read %s: %w", envFile, err)
			}
		} else if !errors.Is(err, os.ErrNotExist) {
			return Config{}, err
		}
	}

	ttl, err := time.ParseDuration(v.GetString("JWT_TTL"))
	if err != nil {
		return Config{}, fmt.Errorf("JWT_TTL: %w", err)
	}
	leaseTTL, err := time.ParseDuration(v.GetString("RTC_LEASE_TTL"))
	if err != nil {
		return Config{}, fmt.Errorf("RTC_LEASE_TTL: %w", err)
	}
	var origins []string
	for _, o := range strings.Split(v.GetString("CORS_ALLOW_ORIGINS"), ",") {
		if o = strings.TrimSpace(o); o != "" {
			origins = append(origins, o)
		}
	}
	return Config{
		Port:                 v.GetInt("PORT"),
		LogLevel:             v.GetString("LOG_LEVEL"),
		LogFormat:            v.GetString("LOG_FORMAT"),
		CORSAllowOrigins:     origins,
		JWTPrivateKeyFile:    v.GetString("JWT_PRIVATE_KEY_FILE"),
		JWTIssuer:            v.GetString("JWT_ISSUER"),
		JWTTTL:               ttl,
		AWSRegion:            v.GetString("AWS_REGION"),
		DynamoDBEndpoint:     v.GetString("DYNAMODB_ENDPOINT"),
		DynamoDBCreateTables: v.GetBool("DYNAMODB_CREATE_TABLES"),
		UsersTable:           v.GetString("USERS_TABLE"),
		TurretsTable:         v.GetString("TURRETS_TABLE"),
		MQTTBrokerURL:        v.GetString("MQTT_BROKER_URL"),
		MQTTUsername:         v.GetString("MQTT_USERNAME"),
		MQTTPassword:         v.GetString("MQTT_PASSWORD"),
		MQTTClientID:         v.GetString("MQTT_CLIENT_ID"),
		MosquittoPasswdFile:  v.GetString("MOSQUITTO_PASSWD_FILE"),
		MosquittoReloadCmd:   v.GetString("MOSQUITTO_RELOAD_CMD"),

		JWTPrivateKeySSMParam: v.GetString("JWT_PRIVATE_KEY_SSM_PARAM"),
		Publisher:             v.GetString("PUBLISHER"),
		IoTDataEndpoint:       v.GetString("IOT_DATA_ENDPOINT"),
		IoTRobotPolicy:        v.GetString("IOT_ROBOT_POLICY"),

		RTCLeaseTTL:    leaseTTL,
		RTCLeaseIssuer: v.GetString("RTC_LEASE_ISSUER"),

		DevUI: v.GetBool("DEV_UI"),

		GameEnabled: v.GetBool("GAME_ENABLED"),
	}, nil
}
