// Command provision registers one robot (PLAN.md M3):
//
//  1. creates the Turrets item: new robot_id, claim_code_hash, status
//     OFFLINE, desired {version 1, SAFE, armed false}
//  2. publishes that desired document retained on turret/{id}/state/desired
//  3. adds MQTT credentials (username = robot_id) to the Mosquitto password
//     file and reloads the broker
//
// It prints KEY=VALUE lines on stdout (logs go to stderr), including
// CLAIM_QR = the claim QR JSON {"robot_id","claim_code"}, so the output can
// be sourced: go run ./cmd/provision > robot.env
//
// Run from server/ with dynamodb + mosquitto up: go run ./cmd/provision
package main

import (
	"context"
	"crypto/rand"
	"encoding/json"
	"flag"
	"fmt"
	"os"
	"time"

	"github.com/google/uuid"

	"mobturret/server/internal/config"
	"mobturret/server/internal/db"
	"mobturret/server/internal/logger"
	"mobturret/server/internal/mosquitto"
	"mobturret/server/internal/mqtt"
	"mobturret/server/internal/turrets"
)

func main() {
	envFile := flag.String("env", ".env", "env file")
	hwSerial := flag.String("hw-serial", "", "optional hardware serial to record")
	flag.Parse()
	if err := run(*envFile, *hwSerial); err != nil {
		fmt.Fprintln(os.Stderr, "provision:", err)
		os.Exit(1)
	}
}

func run(envFile, hwSerial string) error {
	cfg, err := config.Load(envFile)
	if err != nil {
		return err
	}
	log, err := logger.New("warn", "console") // stderr
	if err != nil {
		return err
	}
	ctx, cancel := context.WithTimeout(context.Background(), time.Minute)
	defer cancel()

	client, err := db.NewClient(ctx, cfg.AWSRegion, cfg.DynamoDBEndpoint)
	if err != nil {
		return err
	}
	repo := db.NewDynamo(client, cfg.UsersTable, cfg.TurretsTable)
	if cfg.DynamoDBCreateTables {
		if err := repo.EnsureTables(ctx, 10*time.Second); err != nil {
			return err
		}
	}

	pub := mqtt.New(mqtt.Options{
		BrokerURL: cfg.MQTTBrokerURL,
		Username:  cfg.MQTTUsername,
		Password:  cfg.MQTTPassword,
		ClientID:  "mobturret-provision-" + uuid.NewString()[:8], // never kick the server's session
	}, log)
	if err := pub.Start(ctx, nil); err != nil {
		return err
	}
	defer pub.Close()

	p, err := turrets.NewService(repo, pub, log).Provision(ctx, hwSerial)
	if err != nil {
		return err
	}

	mqttPassword := rand.Text()
	credErr := mosquitto.SetPassword(cfg.MosquittoPasswdFile, p.RobotID, mqttPassword)
	if credErr == nil {
		credErr = mosquitto.Reload(ctx, cfg.MosquittoReloadCmd)
	}
	// Print even on a credential error: the robot exists and its claim code
	// is shown only once.
	// CLAIM_QR is the exact QR payload the app parses (single-quoted so the
	// file stays sourceable).
	qr, err := json.Marshal(map[string]string{"robot_id": p.RobotID, "claim_code": p.ClaimCode})
	if err != nil {
		return err
	}
	fmt.Printf("ROBOT_ID=%s\nCLAIM_CODE=%s\nCLAIM_QR='%s'\nMQTT_USERNAME=%s\nMQTT_PASSWORD=%s\n",
		p.RobotID, p.ClaimCode, qr, p.RobotID, mqttPassword)
	if credErr != nil {
		return fmt.Errorf("MQTT credentials not active (fix, then restart mosquitto): %w", credErr)
	}
	return nil
}
