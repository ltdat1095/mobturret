package db

import (
	"context"
	"errors"
	"fmt"
	"maps"
	"strconv"
	"time"

	"github.com/aws/aws-sdk-go-v2/aws"
	awsconfig "github.com/aws/aws-sdk-go-v2/config"
	"github.com/aws/aws-sdk-go-v2/credentials"
	"github.com/aws/aws-sdk-go-v2/service/dynamodb"
	"github.com/aws/aws-sdk-go-v2/service/dynamodb/types"

	"mobturret/server/internal/payload"
)

const (
	emailIndex = "email-index"
	ownerIndex = "owner-index"
)

// NewClient returns a DynamoDB client. A non-empty endpoint (DynamoDB Local)
// uses static dummy credentials.
func NewClient(ctx context.Context, region, endpoint string) (*dynamodb.Client, error) {
	opts := []func(*awsconfig.LoadOptions) error{awsconfig.WithRegion(region)}
	if endpoint != "" {
		opts = append(opts, awsconfig.WithCredentialsProvider(credentials.NewStaticCredentialsProvider("local", "local", "")))
	}
	cfg, err := awsconfig.LoadDefaultConfig(ctx, opts...)
	if err != nil {
		return nil, err
	}
	return dynamodb.NewFromConfig(cfg, func(o *dynamodb.Options) {
		if endpoint != "" {
			o.BaseEndpoint = aws.String(endpoint)
		}
	}), nil
}

// Dynamo implements Users and Turrets.
type Dynamo struct {
	c            *dynamodb.Client
	usersTable   string
	turretsTable string
}

func NewDynamo(c *dynamodb.Client, usersTable, turretsTable string) *Dynamo {
	return &Dynamo{c: c, usersTable: usersTable, turretsTable: turretsTable}
}

// EnsureTables creates both tables (with their GSIs) if missing. Dev only;
// from Phase 2 the tables come from CloudFormation. It retries for up to
// `wait` while the endpoint is not reachable yet (container start-up).
func (d *Dynamo) EnsureTables(ctx context.Context, wait time.Duration) error {
	deadline := time.Now().Add(wait)
	for {
		_, err := d.c.ListTables(ctx, &dynamodb.ListTablesInput{Limit: aws.Int32(1)})
		if err == nil {
			break
		}
		if time.Now().After(deadline) {
			return fmt.Errorf("dynamodb not reachable: %w", err)
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(time.Second):
		}
	}
	if err := d.createTable(ctx, d.usersTable, "user_id", emailIndex, "email"); err != nil {
		return err
	}
	return d.createTable(ctx, d.turretsTable, "robot_id", ownerIndex, "owner_id")
}

func (d *Dynamo) createTable(ctx context.Context, name, pk, index, indexPK string) error {
	_, err := d.c.CreateTable(ctx, &dynamodb.CreateTableInput{
		TableName:   aws.String(name),
		BillingMode: types.BillingModePayPerRequest,
		AttributeDefinitions: []types.AttributeDefinition{
			{AttributeName: aws.String(pk), AttributeType: types.ScalarAttributeTypeS},
			{AttributeName: aws.String(indexPK), AttributeType: types.ScalarAttributeTypeS},
		},
		KeySchema: []types.KeySchemaElement{{AttributeName: aws.String(pk), KeyType: types.KeyTypeHash}},
		GlobalSecondaryIndexes: []types.GlobalSecondaryIndex{{
			IndexName:  aws.String(index),
			KeySchema:  []types.KeySchemaElement{{AttributeName: aws.String(indexPK), KeyType: types.KeyTypeHash}},
			Projection: &types.Projection{ProjectionType: types.ProjectionTypeAll},
		}},
	})
	var inUse *types.ResourceInUseException
	if err != nil && !errors.As(err, &inUse) {
		return fmt.Errorf("create table %s: %w", name, err)
	}
	return dynamodb.NewTableExistsWaiter(d.c).Wait(ctx, &dynamodb.DescribeTableInput{TableName: aws.String(name)}, 30*time.Second)
}

// DeleteTables drops both tables (integration tests).
func (d *Dynamo) DeleteTables(ctx context.Context) error {
	for _, t := range []string{d.usersTable, d.turretsTable} {
		if _, err := d.c.DeleteTable(ctx, &dynamodb.DeleteTableInput{TableName: aws.String(t)}); err != nil {
			return err
		}
	}
	return nil
}

// ---- Users ----

func (d *Dynamo) CreateUser(ctx context.Context, u User) error {
	// The GSI cannot enforce uniqueness; two concurrent signups with the same
	// email could both pass this check (acceptable for Phase 1, see CLAUDE.md).
	if _, err := d.GetUserByEmail(ctx, u.Email); err == nil {
		return ErrEmailTaken
	} else if !errors.Is(err, ErrNotFound) {
		return err
	}
	_, err := d.c.PutItem(ctx, &dynamodb.PutItemInput{
		TableName: aws.String(d.usersTable),
		Item: map[string]types.AttributeValue{
			"user_id":       s(u.UserID),
			"email":         s(u.Email),
			"password_hash": s(u.PasswordHash),
			"created_at":    n(u.CreatedAtMs),
		},
		ConditionExpression: aws.String("attribute_not_exists(user_id)"),
	})
	return err
}

func (d *Dynamo) GetUser(ctx context.Context, userID string) (User, error) {
	out, err := d.c.GetItem(ctx, &dynamodb.GetItemInput{
		TableName: aws.String(d.usersTable),
		Key:       map[string]types.AttributeValue{"user_id": s(userID)},
	})
	if err != nil {
		return User{}, err
	}
	if out.Item == nil {
		return User{}, ErrNotFound
	}
	return userFromItem(out.Item), nil
}

func (d *Dynamo) GetUserByEmail(ctx context.Context, email string) (User, error) {
	out, err := d.c.Query(ctx, &dynamodb.QueryInput{
		TableName:                 aws.String(d.usersTable),
		IndexName:                 aws.String(emailIndex),
		KeyConditionExpression:    aws.String("email = :e"),
		ExpressionAttributeValues: map[string]types.AttributeValue{":e": s(email)},
	})
	if err != nil {
		return User{}, err
	}
	if len(out.Items) == 0 {
		return User{}, ErrNotFound
	}
	return userFromItem(out.Items[0]), nil
}

func userFromItem(it map[string]types.AttributeValue) User {
	return User{
		UserID:       getS(it, "user_id"),
		Email:        getS(it, "email"),
		PasswordHash: getS(it, "password_hash"),
		CreatedAtMs:  getN(it, "created_at"),
	}
}

// ---- Turrets ----

func (d *Dynamo) CreateTurret(ctx context.Context, t Turret) error {
	desired, err := t.Desired.Doc()
	if err != nil {
		return err
	}
	desiredAV, err := toAV(desired)
	if err != nil {
		return err
	}
	item := map[string]types.AttributeValue{
		"robot_id":        s(t.RobotID),
		"claim_code_hash": s(t.ClaimCodeHash),
		"status":          s(t.Status),
		"desired":         desiredAV,
	}
	if t.HWSerial != "" {
		item["hw_serial"] = s(t.HWSerial)
	}
	_, err = d.c.PutItem(ctx, &dynamodb.PutItemInput{
		TableName:           aws.String(d.turretsTable),
		Item:                item,
		ConditionExpression: aws.String("attribute_not_exists(robot_id)"),
	})
	return err
}

func (d *Dynamo) GetTurret(ctx context.Context, robotID string) (Turret, error) {
	out, err := d.c.GetItem(ctx, &dynamodb.GetItemInput{
		TableName:      aws.String(d.turretsTable),
		Key:            map[string]types.AttributeValue{"robot_id": s(robotID)},
		ConsistentRead: aws.Bool(true),
	})
	if err != nil {
		return Turret{}, err
	}
	if out.Item == nil {
		return Turret{}, ErrNotFound
	}
	return turretFromItem(out.Item)
}

func (d *Dynamo) ListTurretsByOwner(ctx context.Context, ownerID string) ([]Turret, error) {
	p := dynamodb.NewQueryPaginator(d.c, &dynamodb.QueryInput{
		TableName:                 aws.String(d.turretsTable),
		IndexName:                 aws.String(ownerIndex),
		KeyConditionExpression:    aws.String("owner_id = :o"),
		ExpressionAttributeValues: map[string]types.AttributeValue{":o": s(ownerID)},
	})
	res := []Turret{}
	for p.HasMorePages() {
		page, err := p.NextPage(ctx)
		if err != nil {
			return nil, err
		}
		for _, it := range page.Items {
			t, err := turretFromItem(it)
			if err != nil {
				return nil, err
			}
			res = append(res, t)
		}
	}
	return res, nil
}

func (d *Dynamo) ClaimTurret(ctx context.Context, robotID, ownerID string) error {
	_, err := d.c.UpdateItem(ctx, &dynamodb.UpdateItemInput{
		TableName:                 aws.String(d.turretsTable),
		Key:                       map[string]types.AttributeValue{"robot_id": s(robotID)},
		UpdateExpression:          aws.String("SET owner_id = :o"),
		ConditionExpression:       aws.String("attribute_exists(robot_id) AND attribute_not_exists(owner_id)"),
		ExpressionAttributeValues: map[string]types.AttributeValue{":o": s(ownerID)},
	})
	if isConditionFailed(err) {
		return ErrAlreadyClaimed
	}
	return err
}

func (d *Dynamo) PutDesired(ctx context.Context, robotID string, prevVersion int64, des payload.Desired) error {
	doc, err := des.Doc()
	if err != nil {
		return err
	}
	av, err := toAV(doc)
	if err != nil {
		return err
	}
	_, err = d.c.UpdateItem(ctx, &dynamodb.UpdateItemInput{
		TableName:                 aws.String(d.turretsTable),
		Key:                       map[string]types.AttributeValue{"robot_id": s(robotID)},
		UpdateExpression:          aws.String("SET desired = :d"),
		ConditionExpression:       aws.String("desired.version = :prev"),
		ExpressionAttributeValues: map[string]types.AttributeValue{":d": av, ":prev": n(prevVersion)},
	})
	if isConditionFailed(err) {
		return ErrVersionConflict
	}
	return err
}

func (d *Dynamo) SetReported(ctx context.Context, robotID string, doc payload.Doc, seenMs int64) error {
	fw, _ := payload.String(doc, "firmware_version")
	return d.setDoc(ctx, robotID, "reported", doc, seenMs, map[string]types.AttributeValue{"firmware_version": s(fw)})
}

func (d *Dynamo) SetTelemetry(ctx context.Context, robotID string, doc payload.Doc, seenMs int64) error {
	return d.setDoc(ctx, robotID, "last_telemetry", doc, seenMs, nil)
}

func (d *Dynamo) SetStatus(ctx context.Context, robotID, status string, atMs, seenMs int64) error {
	err := d.updateIf(ctx, robotID, map[string]types.AttributeValue{"status": s(status), "status_ms": n(atMs)}, seenMs,
		"attribute_not_exists(#sm) OR #sm <= :at",
		map[string]string{"#sm": "status_ms"}, map[string]types.AttributeValue{":at": n(atMs)})
	if errors.Is(err, errConditionFailed) {
		return ErrStaleStatus
	}
	return err
}

func (d *Dynamo) setDoc(ctx context.Context, robotID, attr string, doc payload.Doc, seenMs int64, extra map[string]types.AttributeValue) error {
	av, err := toAV(doc)
	if err != nil {
		return err
	}
	set := map[string]types.AttributeValue{attr: av}
	for k, v := range extra {
		set[k] = v
	}
	return d.update(ctx, robotID, set, seenMs)
}

// update SETs the given top-level attributes (+ last_seen) on an existing robot.
func (d *Dynamo) update(ctx context.Context, robotID string, set map[string]types.AttributeValue, seenMs int64) error {
	return d.updateIf(ctx, robotID, set, seenMs, "", nil, nil)
}

// updateIf is update with an extra condition (cond, with its own names and
// values). A failed condition on an existing robot is errConditionFailed.
func (d *Dynamo) updateIf(ctx context.Context, robotID string, set map[string]types.AttributeValue, seenMs int64,
	cond string, condNames map[string]string, condValues map[string]types.AttributeValue) error {
	if seenMs > 0 {
		set["last_seen"] = n(seenMs)
	}
	expr := ""
	names := map[string]string{}
	values := map[string]types.AttributeValue{}
	i := 0
	for k, v := range set {
		if expr != "" {
			expr += ", "
		}
		expr += fmt.Sprintf("#a%d = :v%d", i, i)
		names[fmt.Sprintf("#a%d", i)] = k
		values[fmt.Sprintf(":v%d", i)] = v
		i++
	}
	condition := "attribute_exists(robot_id)"
	if cond != "" {
		condition += " AND (" + cond + ")"
		maps.Copy(names, condNames)
		maps.Copy(values, condValues)
	}
	_, err := d.c.UpdateItem(ctx, &dynamodb.UpdateItemInput{
		TableName:                 aws.String(d.turretsTable),
		Key:                       map[string]types.AttributeValue{"robot_id": s(robotID)},
		UpdateExpression:          aws.String("SET " + expr),
		ConditionExpression:       aws.String(condition),
		ExpressionAttributeNames:  names,
		ExpressionAttributeValues: values,
	})
	if isConditionFailed(err) {
		if cond == "" {
			return ErrNotFound
		}
		// Tell "no such robot" from "extra condition failed".
		if _, gerr := d.GetTurret(ctx, robotID); gerr != nil {
			return gerr
		}
		return errConditionFailed
	}
	return err
}

var errConditionFailed = errors.New("condition failed")

func turretFromItem(it map[string]types.AttributeValue) (Turret, error) {
	t := Turret{
		RobotID:         getS(it, "robot_id"),
		OwnerID:         getS(it, "owner_id"),
		ClaimCodeHash:   getS(it, "claim_code_hash"),
		HWSerial:        getS(it, "hw_serial"),
		Status:          getS(it, "status"),
		LastSeenMs:      getN(it, "last_seen"),
		FirmwareVersion: getS(it, "firmware_version"),
	}
	if t.Status == "" {
		t.Status = payload.StatusOffline
	}
	var err error
	if av, ok := it["desired"]; ok {
		var doc payload.Doc
		if doc, err = avToDoc(av); err != nil {
			return t, err
		}
		if t.Desired, err = payload.DesiredFromDoc(doc); err != nil {
			return t, err
		}
	}
	if av, ok := it["reported"]; ok {
		if t.Reported, err = avToDoc(av); err != nil {
			return t, err
		}
	}
	if av, ok := it["last_telemetry"]; ok {
		if t.LastTelemetry, err = avToDoc(av); err != nil {
			return t, err
		}
	}
	return t, nil
}

func isConditionFailed(err error) bool {
	var ccf *types.ConditionalCheckFailedException
	return errors.As(err, &ccf)
}

func s(v string) types.AttributeValue { return &types.AttributeValueMemberS{Value: v} }
func n(v int64) types.AttributeValue {
	return &types.AttributeValueMemberN{Value: strconv.FormatInt(v, 10)}
}

func getS(it map[string]types.AttributeValue, k string) string {
	if v, ok := it[k].(*types.AttributeValueMemberS); ok {
		return v.Value
	}
	return ""
}

func getN(it map[string]types.AttributeValue, k string) int64 {
	if v, ok := it[k].(*types.AttributeValueMemberN); ok {
		i, _ := strconv.ParseInt(v.Value, 10, 64)
		return i
	}
	return 0
}
