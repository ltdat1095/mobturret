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
//
// With --iot (Phase 2, AWS) steps 2-3 become: create IoT thing <robot_id>
// with a new active certificate and the robot policy (--iot-policy /
// IOT_ROBOT_POLICY), publish the desired document through the IoT Data
// Plane, write secrets/robots/<robot_id>/{cert,key}.pem and print
// BROKER_URL, MQTT_CERT_FILE, MQTT_KEY_FILE instead of MQTT_USERNAME /
// MQTT_PASSWORD (see iot.go).
package main

import (
	"context"
	"crypto/rand"
	"encoding/json"
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"time"

	awsconfig "github.com/aws/aws-sdk-go-v2/config"
	awsiot "github.com/aws/aws-sdk-go-v2/service/iot"
	"github.com/google/uuid"

	"mobturret/server/internal/config"
	"mobturret/server/internal/db"
	"mobturret/server/internal/iot"
	"mobturret/server/internal/logger"
	"mobturret/server/internal/mosquitto"
	"mobturret/server/internal/mqtt"
	"mobturret/server/internal/turrets"
)

func main() {
	envFile := flag.String("env", ".env", "env file")
	hwSerial := flag.String("hw-serial", "", "optional hardware serial to record")
	useIoT := flag.Bool("iot", false, "register on AWS IoT Core (thing + certificate) instead of Mosquitto")
	policy := flag.String("iot-policy", "", "IoT robot policy name (default IOT_ROBOT_POLICY)")
	flag.Parse()
	var err error
	if *useIoT {
		err = runIoT(*envFile, *hwSerial, *policy)
	} else {
		err = run(*envFile, *hwSerial)
	}
	if err != nil {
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

func runIoT(envFile, hwSerial, policy string) error {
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
	awsCfg, err := awsconfig.LoadDefaultConfig(ctx, awsconfig.WithRegion(cfg.AWSRegion))
	if err != nil {
		return err
	}
	if policy == "" {
		policy = cfg.IoTRobotPolicy
	}
	p := iotProvisioner{
		api:  awsiot.NewFromConfig(awsCfg),
		repo: db.NewDynamo(client, cfg.UsersTable, cfg.TurretsTable),
		newPub: func(ctx context.Context, endpoint string) (turrets.Publisher, error) {
			c, err := iot.NewDataPlaneClient(ctx, cfg.AWSRegion, endpoint)
			if err != nil {
				return nil, err
			}
			return iot.NewPublisher(c), nil
		},
		log:        log,
		secretsDir: filepath.Join("secrets", "robots"),
	}
	return p.run(ctx, os.Stdout, hwSerial, policy, cfg.IoTDataEndpoint)
}
