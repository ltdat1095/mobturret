#!/usr/bin/env bash
# Deploy every MobTurret stack of <env>, in order:
#   cfn-lint -> 00-base -> 10-storage -> Lambda zips (package if missing)
#   -> JWT key in SSM (create if missing) -> 20-lambdas -> 30-api -> 40-iot
# then print ApiUrl and RobotPolicyName. Re-running is safe.
#
# Usage: server/aws/scripts/deploy.sh <env>
# Needs: cfn-lint, aws CLI with credentials, openssl, go (for packaging).
# The Lambdas run the code committed at HEAD (zips are keyed by git sha).
set -euo pipefail

env="${1:?usage: $0 <env>}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
aws_dir="$(dirname "$here")"
server_dir="$(dirname "$aws_dir")"
params="$aws_dir/params/$env.json"
[[ -f "$params" ]] || { echo "missing $params" >&2; exit 1; }

# params/<env>.json is a flat object of string values; every key becomes a
# Key=Value override (`aws cloudformation deploy` ignores keys a template
# does not declare, e.g. Region).
mapfile -t overrides < <(sed -n 's/^[[:space:]]*"\([A-Za-z0-9]*\)"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1=\2/p' "$params")
region="$(sed -n 's/^[[:space:]]*"Region"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$params")"
region="${region:-${AWS_REGION:-}}"
[[ -n "$region" ]] || { echo "no Region in $params and AWS_REGION unset" >&2; exit 1; }

# Git Bash on Windows: paths for the native aws.exe ("file://..." values).
native() { if command -v cygpath >/dev/null; then cygpath -m "$1"; else printf '%s' "$1"; fi; }

output() { # output <stack suffix> <output key>
  aws cloudformation describe-stacks --region "$region" --stack-name "mobturret-$env-$1" \
    --query "Stacks[0].Outputs[?OutputKey=='$2'].OutputValue" --output text | tr -d '\r'
}

deploy_stack() { # deploy_stack <stack suffix> <template> [Key=Value...]
  local name="$1" template="$2"
  shift 2
  echo "== mobturret-$env-$name ($template)"
  aws cloudformation deploy --region "$region" \
    --stack-name "mobturret-$env-$name" \
    --template-file "$aws_dir/templates/$template" \
    --capabilities CAPABILITY_NAMED_IAM \
    --no-fail-on-empty-changeset \
    --tags project=mobturret "env=$env" \
    --parameter-overrides "Env=$env" "${overrides[@]}" "$@"
}

cfn-lint --regions "$region" -- "$aws_dir"/templates/*.yaml

deploy_stack base 00-base.yaml
deploy_stack storage 10-storage.yaml

sha="$(git -C "$server_dir" rev-parse --short HEAD)"
bucket="$(output base DeployBucketName)"
api_key="lambdas/$sha/api.zip"
ingest_key="lambdas/$sha/ingest.zip"
if ! aws s3api head-object --region "$region" --bucket "$bucket" --key "$api_key" >/dev/null 2>&1 ||
   ! aws s3api head-object --region "$region" --bucket "$bucket" --key "$ingest_key" >/dev/null 2>&1; then
  bash "$here/package-lambdas.sh" "$env"
fi

# CloudFormation cannot create SecureStrings. Never overwritten once created:
# rotating it invalidates every issued JWT. MSYS_NO_PATHCONV stops Git Bash
# from rewriting the /mobturret/... name into a Windows path.
ssm_name="/mobturret/$env/jwt_es256_pem"
found="$(MSYS_NO_PATHCONV=1 aws ssm describe-parameters --region "$region" \
  --parameter-filters "Key=Name,Values=$ssm_name" --query 'length(Parameters)' --output text | tr -d '\r')"
if [[ "$found" == 0 ]]; then
  key_dir="$(mktemp -d)"
  trap 'rm -rf "$key_dir"' EXIT
  (umask 077 && openssl ecparam -name prime256v1 -genkey -noout |
    openssl pkcs8 -topk8 -nocrypt -out "$key_dir/jwt.pem")
  MSYS_NO_PATHCONV=1 aws ssm put-parameter --region "$region" --name "$ssm_name" \
    --type SecureString --tier Standard --description "MobTurret $env JWT ES256 signing key (PKCS#8 PEM)" \
    --value "file://$(native "$key_dir/jwt.pem")" >/dev/null
  rm -rf "$key_dir"
  echo "created SSM SecureString $ssm_name"
fi

iot_endpoint="$(aws iot describe-endpoint --region "$region" --endpoint-type iot:Data-ATS \
  --query endpointAddress --output text | tr -d '\r')"

deploy_stack lambdas 20-lambdas.yaml \
  "ApiCodeKey=$api_key" "IngestCodeKey=$ingest_key" "IotDataEndpoint=$iot_endpoint"
deploy_stack api 30-api.yaml
deploy_stack iot 40-iot.yaml

echo "ApiUrl=$(output api ApiUrl)"
echo "RobotPolicyName=$(output iot RobotPolicyName)"
