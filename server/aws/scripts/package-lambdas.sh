#!/usr/bin/env bash
# Build the api and ingest Lambdas (linux/arm64, provided.al2023), zip each
# as `bootstrap` and upload them to the deploy bucket of <env> under
# lambdas/<git short sha>/. Prints the S3 keys.
#
# Usage: server/aws/scripts/package-lambdas.sh <env>
# Needs: go, aws CLI with credentials, the mobturret-<env>-base stack.
set -euo pipefail

env="${1:?usage: $0 <env>}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
aws_dir="$(dirname "$here")"
server_dir="$(dirname "$aws_dir")"
params="$aws_dir/params/$env.json"
[[ -f "$params" ]] || { echo "missing $params" >&2; exit 1; }

region="$(sed -n 's/^[[:space:]]*"Region"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$params")"
region="${region:-${AWS_REGION:-}}"
[[ -n "$region" ]] || { echo "no Region in $params and AWS_REGION unset" >&2; exit 1; }

# Zips are keyed by commit, so the code must be committed.
if [[ -n "$(git -C "$server_dir" status --porcelain -- . ':(exclude)aws')" ]]; then
  echo "server/ has uncommitted changes; commit first (zips are keyed by git sha)" >&2
  exit 1
fi
sha="$(git -C "$server_dir" rev-parse --short HEAD)"

bucket="$(aws cloudformation describe-stacks --region "$region" --stack-name "mobturret-$env-base" \
  --query "Stacks[0].Outputs[?OutputKey=='DeployBucketName'].OutputValue" --output text | tr -d '\r')"
[[ -n "$bucket" && "$bucket" != None ]] || { echo "deploy bucket not found (deploy mobturret-$env-base first)" >&2; exit 1; }

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

for fn in api ingest; do
  mkdir -p "$work/$fn"
  (cd "$server_dir" && GOOS=linux GOARCH=arm64 CGO_ENABLED=0 \
    go build -tags lambda.norpc -o "$work/$fn/bootstrap" "./cmd/lambda-$fn")
  # build-lambda-zip sets the executable bit in the zip, also on Windows.
  (cd "$work/$fn" && go run github.com/aws/aws-lambda-go/cmd/build-lambda-zip@v1.55.1 -o "$fn.zip" bootstrap)
  key="lambdas/$sha/$fn.zip"
  aws s3 cp --region "$region" --only-show-errors "$work/$fn/$fn.zip" "s3://$bucket/$key"
  echo "$key"
done
