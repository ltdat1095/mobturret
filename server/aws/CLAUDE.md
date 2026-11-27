# aws — CloudFormation templates

**Status: P2-M2 written, not yet deployed.** Templates pass `cfn-lint`
(also in CI); the first real deploy is P2-M4 (`PLAN.md`).

All AWS infrastructure for MobTurret lives here as raw CloudFormation
templates (YAML). No CDK / SAM / Terraform — explicit choice so the
deploy surface is the same syntax AWS consumes.

## Layout

```
server/aws/
├── templates/
│   ├── 00-base.yaml       # deploy bucket (versioned, SSE-S3, public access blocked, TLS-only)
│   ├── 10-storage.yaml    # DynamoDB Users (GSI email-index), Turrets (sparse GSI owner-index)
│   ├── 20-lambdas.yaml    # api + ingest functions, execution roles, log groups
│   ├── 30-api.yaml        # HTTP API, $default route + stage, access log group
│   └── 40-iot.yaml        # robot IoT policy, topic rules -> ingest, rule error log
├── params/
│   └── dev.json           # flat {"Key": "string"}; every key -> Key=Value override
└── scripts/
    ├── deploy.sh          # cfn-lint -> stacks in order -> SSM key -> outputs
    └── package-lambdas.sh # arm64 bootstrap zips -> s3://<deploy bucket>/lambdas/<sha>/
```

Stacks are `mobturret-<env>-{base,storage,lambdas,api,iot}`, deployed in
file order. Every template takes `Env` (`dev` | `prod`). Lambdas come
before the API and IoT stacks because those consume the function ARNs
(the original plan had `40-api` / `50-lambdas` the other way round).
Lambda roles live next to their functions, so there is no `20-iam`.
S3 media, SNS/FCM and KVS stacks come with P2-M5 / Phase 3 (`50-`, `60-`).

| Stack | Exports (`mobturret-<env>-…`) |
|---|---|
| base | `DeployBucketName` |
| storage | `UsersTableName`, `UsersTableArn`, `TurretsTableName`, `TurretsTableArn` |
| lambdas | `ApiFunctionArn`, `IngestFunctionArn` |
| api | `ApiUrl` |
| iot | `RobotPolicyName` |

### Lambdas (`20-lambdas`)

Both `provided.al2023`, `arm64`, handler `bootstrap`, code from the
deploy bucket (`ApiCodeKey` / `IngestCodeKey` =
`lambdas/<git short sha>/{api,ingest}.zip`). Log groups
`/aws/lambda/mobturret-<env>-{api,ingest}` are created by the template.

| Env var | api | ingest |
|---|---|---|
| `LOG_FORMAT` | `json` | `json` |
| `LOG_LEVEL` | param `LogLevel` | param `LogLevel` |
| `USERS_TABLE` / `TURRETS_TABLE` | `mobturret-<env>-Users` / `-Turrets` | same |
| `JWT_ISSUER` | `mobturret-<env>` | — |
| `JWT_TTL` | param `JwtTtl` | — |
| `JWT_PRIVATE_KEY_SSM_PARAM` | `/mobturret/<env>/jwt_es256_pem` | — |
| `CORS_ALLOW_ORIGINS` | param `CorsAllowOrigins` | — |
| `PUBLISHER` | `iot` | `iot` |
| `IOT_DATA_ENDPOINT` | `https://<IotDataEndpoint>` | same |
| `DYNAMODB_CREATE_TABLES` | `false` | `false` |

`AWS_REGION` is set by Lambda itself. IAM:
- **api** — `GetItem/PutItem/UpdateItem/DeleteItem/Query` on both
  tables, `Query` on `email-index` / `owner-index`; `ssm:GetParameter`
  on the JWT parameter; `kms:Decrypt` on `key/*` of the account, only
  via SSM and only with encryption context `PARAMETER_ARN` = that
  parameter (the `aws/ssm` key ARN is not known up front);
  `iot:Publish` + `iot:RetainPublish` on `topic/turret/*/state/desired`.
- **ingest** — `GetItem/PutItem/UpdateItem` on Turrets.
- Both — `logs:CreateLogStream/PutLogEvents` on their own log group.

### API (`30-api`)

HTTP API, one `$default` route → api Lambda (payload format 2.0),
`$default` stage with auto-deploy and JSON access logs to
`/aws/apigateway/mobturret-<env>-access`. No API Gateway CORS and no
authorizer: the Gin engine answers OPTIONS and verifies the ES256 JWT.

### IoT (`40-iot`)

- **Policy `mobturret-<env>-robot`** — attached to each robot cert by
  `cmd/provision --iot` (P2-M3). Client ID = thing name = `robot_id`,
  enforced by `iot:Connect` on `client/${iot:Connection.Thing.ThingName}`
  with `iot:Connection.Thing.IsAttached`. Publish + RetainPublish on
  its own `state/reported`, `status`, `telemetry`, `evt/*`, `req/*`;
  Subscribe/Receive on its own `state/desired` and `resp/*`. The LWT
  (retained `status`) is checked against Publish + RetainPublish on
  `status` at CONNECT, which this covers.
- **Topic rules** (SQL `2016-03-23`), each → ingest Lambda, each with
  its own `AWS::Lambda::Permission` (SourceArn = rule ARN):
  `mobturret_<env>_reported|telemetry|status` —
  `SELECT encode(*, 'base64') AS payload_b64, topic() AS topic, timestamp() AS rx_ms FROM 'turret/+/…'`;
  `mobturret_<env>_disconnected` — `SELECT * FROM '$aws/events/presence/disconnected/+'`.
  One rule per topic because IoT SQL takes a single topic filter and a
  `turret/+/#` rule would also fire (and bill) on desired/evt/req.
- **Error action** → CloudWatch Logs `/aws/iot/mobturret-<env>-rule-errors`
  via a role limited to that log group.

## Conventions

- **YAML, not JSON.** Easier diffs, comments allowed.
- **No transforms.** No `AWS::LanguageExtensions` / SAM — vanilla CFN.
- **Parameters over hard-coding.** Region and per-env values live in
  `params/<env>.json`; account ID only via `${AWS::AccountId}`.
- **All IAM scoped tight.** No `*` actions in any grant. The only
  `s3:*` is the bucket policy's TLS-only *Deny*. Resource wildcards
  only where the name is not known (`topic/turret/*/…`, the `aws/ssm`
  KMS key — conditioned as above).
- **Stateful resources are retained:** tables and the deploy bucket
  have `DeletionPolicy: Retain`; deleting a stack leaves them, and a
  re-create with the same names fails until they are deleted by hand.
  Log groups are deleted with their stack.

## Validation

```bash
cfn-lint --regions ap-southeast-1 --include-checks I -- server/aws/templates/*.yaml
```

Clean with zero errors, warnings and informational findings (CI job
`cfn_lint`, pinned `cfn-lint==1.51.5`). `cfn-nag` is not used.

## Deploy

Prereqs: AWS CLI v2 with credentials for the target account, `cfn-lint`,
`openssl`, Go (bash 4+; Git Bash works on Windows).

```bash
server/aws/scripts/deploy.sh dev
#   ApiUrl=https://<api-id>.execute-api.ap-southeast-1.amazonaws.com
#   RobotPolicyName=mobturret-dev-robot
```

`deploy.sh <env>`:
1. `cfn-lint` all templates.
2. Deploys `base`, `storage` (`aws cloudformation deploy`,
   `CAPABILITY_NAMED_IAM`, waits for each, no-op if unchanged).
3. If `lambdas/<HEAD short sha>/{api,ingest}.zip` are not in the
   deploy bucket, runs `package-lambdas.sh <env>`.
4. Creates the SecureString `/mobturret/<env>/jwt_es256_pem` (P-256,
   PKCS#8 PEM, `alias/aws/ssm`) **only if absent** — never rotated by
   the script, since that would invalidate every issued JWT. The key
   is written to a temp file (mode 600), never echoed, then deleted.
5. Looks up the IoT `iot:Data-ATS` endpoint (CFN cannot) and deploys
   `lambdas`, then `api`, then `iot`.
6. Prints `ApiUrl` and `RobotPolicyName`.

`package-lambdas.sh <env>` builds
`GOOS=linux GOARCH=arm64 CGO_ENABLED=0 go build -tags lambda.norpc -o bootstrap ./cmd/lambda-{api,ingest}`,
zips with `build-lambda-zip` (keeps the executable bit, also on
Windows), uploads, and prints the keys. It refuses to run when
`server/` (outside `aws/`) has uncommitted changes, because the zip
key is the commit sha. Lambdas therefore always run committed code.

Region: `Region` in `params/<env>.json`, else `AWS_REGION`.

## Cost (dev, idle ≈ $0)

On-demand DynamoDB (+ PITR, billed per GB of table data), HTTP API and
Lambda per request, IoT Core per connection-minute / message / rule
trigger, CloudWatch Logs ingestion (14-day retention), a few MB in S3.
No NAT, no VPC, no KMS CMK, no provisioned capacity.

## Settled

- Single account, one stack set per env (`dev`, `prod`), single
  region `ap-southeast-1` (`PLAN.md` Phase 2 decisions).
- No `AWS::LanguageExtensions`.
- No custom domain yet: the default `execute-api` URL is the API base.

## Open questions

- Multi-account (orgs / OUs) for prod — Phase 5.
- Cross-region replication / StackSets — Phase 5 (multi-region).
- Own domain via Route53 + ACM — when the app ships.
- Stage throttling as a cost guard on the public API — after P2-M4.

## Related docs

- [`../CLAUDE.md`](../CLAUDE.md) — server subproject overview
- [`../../PLAN.md`](../../PLAN.md) — Phase 2 decisions and milestones
- [`../../design.md`](../../design.md) §3.2 (topics), §4 (cloud infra),
  §5 (DynamoDB) — authoritative spec
