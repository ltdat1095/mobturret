package config

import (
	"slices"
	"testing"
	"time"
)

// On Lambda there is no .env file: everything comes from the environment.
func TestLoadEnvOnly(t *testing.T) {
	t.Chdir(t.TempDir())
	env := map[string]string{
		"LOG_FORMAT":                "json",
		"LOG_LEVEL":                 "debug",
		"USERS_TABLE":               "mobturret-dev-Users",
		"TURRETS_TABLE":             "mobturret-dev-Turrets",
		"JWT_ISSUER":                "mobturret-dev",
		"JWT_TTL":                   "12h",
		"CORS_ALLOW_ORIGINS":        "https://a.example, https://b.example",
		"JWT_PRIVATE_KEY_SSM_PARAM": "/mobturret/dev/jwt_es256_pem",
		"PUBLISHER":                 "iot",
		"IOT_DATA_ENDPOINT":         "https://xxxx-ats.iot.ap-southeast-1.amazonaws.com",
		"DYNAMODB_CREATE_TABLES":    "false",
		"AWS_REGION":                "ap-southeast-1",
	}
	for k, v := range env {
		t.Setenv(k, v)
	}
	c, err := Load(".env")
	if err != nil {
		t.Fatal(err)
	}
	if c.LogFormat != "json" || c.LogLevel != "debug" || c.UsersTable != "mobturret-dev-Users" ||
		c.TurretsTable != "mobturret-dev-Turrets" || c.JWTIssuer != "mobturret-dev" || c.JWTTTL != 12*time.Hour ||
		!slices.Equal(c.CORSAllowOrigins, []string{"https://a.example", "https://b.example"}) ||
		c.JWTPrivateKeySSMParam != "/mobturret/dev/jwt_es256_pem" || c.Publisher != "iot" ||
		c.IoTDataEndpoint != env["IOT_DATA_ENDPOINT"] || c.DynamoDBCreateTables || c.AWSRegion != "ap-southeast-1" ||
		c.DynamoDBEndpoint != "" {
		t.Fatalf("config %+v", c)
	}
}

func TestLoadDefaults(t *testing.T) {
	t.Chdir(t.TempDir())
	c, err := Load(".env")
	if err != nil {
		t.Fatal(err)
	}
	if c.Publisher != "mqtt" || c.JWTPrivateKeySSMParam != "" || c.JWTPrivateKeyFile != "secrets/jwt_es256.pem" {
		t.Fatalf("defaults %+v", c)
	}
}
