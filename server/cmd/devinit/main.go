// Command devinit bootstraps local dev secrets (idempotent):
//
//   - server/.env from .env.example with a random MQTT_PASSWORD, if missing
//   - the ES256 JWT key at JWT_PRIVATE_KEY_FILE, if missing
//   - the server's entry (MQTT_USERNAME / MQTT_PASSWORD) in the Mosquitto
//     password file, then a best-effort broker reload
//
// Run from server/: go run ./cmd/devinit
package main

import (
	"context"
	"crypto/rand"
	"errors"
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"time"

	"mobturret/server/internal/auth"
	"mobturret/server/internal/config"
	"mobturret/server/internal/mosquitto"
)

func main() {
	envFile := flag.String("env", ".env", "env file to create/use")
	example := flag.String("example", ".env.example", "template for a new env file")
	flag.Parse()
	if err := run(*envFile, *example); err != nil {
		fmt.Fprintln(os.Stderr, "devinit:", err)
		os.Exit(1)
	}
}

func run(envFile, example string) error {
	if _, err := os.Stat(envFile); errors.Is(err, os.ErrNotExist) {
		tpl, err := os.ReadFile(example)
		if err != nil {
			return err
		}
		lines := strings.Split(string(tpl), "\n")
		for i, l := range lines {
			if strings.TrimSpace(strings.TrimSuffix(l, "\r")) == "MQTT_PASSWORD=" {
				lines[i] = "MQTT_PASSWORD=" + rand.Text()
			}
		}
		if err := os.WriteFile(envFile, []byte(strings.Join(lines, "\n")), 0o600); err != nil {
			return err
		}
		fmt.Println("created", envFile, "(random MQTT_PASSWORD)")
	}

	cfg, err := config.Load(envFile)
	if err != nil {
		return err
	}
	if cfg.MQTTPassword == "" {
		return fmt.Errorf("MQTT_PASSWORD is empty in %s", envFile)
	}

	if _, err := os.Stat(cfg.JWTPrivateKeyFile); errors.Is(err, os.ErrNotExist) {
		pemBytes, err := auth.GenerateKeyPEM()
		if err != nil {
			return err
		}
		if err := os.MkdirAll(filepath.Dir(cfg.JWTPrivateKeyFile), 0o700); err != nil {
			return err
		}
		if err := os.WriteFile(cfg.JWTPrivateKeyFile, pemBytes, 0o600); err != nil {
			return err
		}
		fmt.Println("generated ES256 key", cfg.JWTPrivateKeyFile)
	} else if err != nil {
		return err
	} else {
		fmt.Println("kept existing key", cfg.JWTPrivateKeyFile)
	}

	if err := mosquitto.SetPassword(cfg.MosquittoPasswdFile, cfg.MQTTUsername, cfg.MQTTPassword); err != nil {
		return err
	}
	fmt.Printf("set mosquitto user %q in %s\n", cfg.MQTTUsername, cfg.MosquittoPasswdFile)

	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	if err := mosquitto.Reload(ctx, cfg.MosquittoReloadCmd); err != nil {
		fmt.Println("note: broker not reloaded (fine if it is not running yet):", err)
	}
	return nil
}
