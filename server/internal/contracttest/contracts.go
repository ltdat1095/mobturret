// Package contracttest validates payloads and REST responses against the
// shared contract in ../contracts (JSON Schema 2020-12 + OpenAPI 3.1).
// Test-only: imported from _test.go files, never from the server binary.
package contracttest

import (
	"bytes"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"testing"

	"github.com/santhosh-tekuri/jsonschema/v6"
	"gopkg.in/yaml.v3"
)

const (
	baseURL    = "https://mobturret.local/contracts/"
	openapiURL = baseURL + "http/openapi.yaml"
)

type Contracts struct {
	Dir      string // absolute path of contracts/
	compiler *jsonschema.Compiler
	openapi  map[string]any
	mu       sync.Mutex
	cache    map[string]*jsonschema.Schema
}

var (
	once   sync.Once
	loaded *Contracts
	errLd  error
)

// Load finds contracts/ in the working directory or a parent and compiles it.
func Load(t testing.TB) *Contracts {
	t.Helper()
	once.Do(func() { loaded, errLd = load() })
	if errLd != nil {
		t.Fatalf("load contracts: %v", errLd)
	}
	return loaded
}

func load() (*Contracts, error) {
	dir, err := findDir()
	if err != nil {
		return nil, err
	}
	c := jsonschema.NewCompiler()
	c.AssertFormat()
	// openapi.yaml references mqtt/, rtc/ and arena/ schemas.
	for _, sub := range []string{"mqtt", "rtc", "arena"} {
		files, err := filepath.Glob(filepath.Join(dir, sub, "*.schema.json"))
		if err != nil {
			return nil, err
		}
		for _, f := range files {
			b, err := os.ReadFile(f)
			if err != nil {
				return nil, err
			}
			doc, err := jsonschema.UnmarshalJSON(bytes.NewReader(b))
			if err != nil {
				return nil, fmt.Errorf("%s: %w", f, err)
			}
			if err := c.AddResource(baseURL+sub+"/"+filepath.Base(f), doc); err != nil {
				return nil, err
			}
		}
	}
	y, err := os.ReadFile(filepath.Join(dir, "http", "openapi.yaml"))
	if err != nil {
		return nil, err
	}
	var api map[string]any
	if err := yaml.Unmarshal(y, &api); err != nil {
		return nil, err
	}
	// Normalize YAML values to JSON values (json.Number etc.).
	j, err := json.Marshal(api)
	if err != nil {
		return nil, err
	}
	apiDoc, err := jsonschema.UnmarshalJSON(bytes.NewReader(j))
	if err != nil {
		return nil, err
	}
	if err := c.AddResource(openapiURL, apiDoc); err != nil {
		return nil, err
	}
	return &Contracts{Dir: dir, compiler: c, openapi: api, cache: map[string]*jsonschema.Schema{}}, nil
}

func findDir() (string, error) {
	wd, err := os.Getwd()
	if err != nil {
		return "", err
	}
	for d := wd; ; d = filepath.Dir(d) {
		if st, err := os.Stat(filepath.Join(d, "contracts", "mqtt")); err == nil && st.IsDir() {
			return filepath.Join(d, "contracts"), nil
		}
		if filepath.Dir(d) == d {
			return "", fmt.Errorf("contracts/ not found above %s", wd)
		}
	}
}

func (c *Contracts) schema(loc string) (*jsonschema.Schema, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if s, ok := c.cache[loc]; ok {
		return s, nil
	}
	s, err := c.compiler.Compile(loc)
	if err != nil {
		return nil, err
	}
	c.cache[loc] = s
	return s, nil
}

func validate(s *jsonschema.Schema, body []byte) error {
	v, err := jsonschema.UnmarshalJSON(bytes.NewReader(body))
	if err != nil {
		return fmt.Errorf("invalid JSON: %w", err)
	}
	return s.Validate(v)
}

// ValidateMQTT checks body against contracts/mqtt/<schemaFile>.
func (c *Contracts) ValidateMQTT(schemaFile string, body []byte) error {
	s, err := c.schema(baseURL + "mqtt/" + schemaFile)
	if err != nil {
		return err
	}
	return validate(s, body)
}

// ValidateSchema checks body against contracts/<rel> (e.g.
// "arena/referee-hit.schema.json").
func (c *Contracts) ValidateSchema(rel string, body []byte) error {
	s, err := c.schema(baseURL + rel)
	if err != nil {
		return err
	}
	return validate(s, body)
}

// RequireMQTT fails the test if body does not match the schema.
func (c *Contracts) RequireMQTT(t testing.TB, schemaFile string, body []byte) {
	t.Helper()
	if err := c.ValidateMQTT(schemaFile, body); err != nil {
		t.Fatalf("MQTT payload violates %s: %v\n%s", schemaFile, err, body)
	}
}

// RequireResponse fails the test unless (status, body) is a documented
// response of `method pathTemplate` and body matches its schema.
func (c *Contracts) RequireResponse(t testing.TB, method, pathTemplate string, status int, body []byte) {
	t.Helper()
	ptr, err := c.responsePointer(method, pathTemplate, status)
	if err != nil {
		t.Fatalf("%s %s -> %d: %v\n%s", method, pathTemplate, status, err, body)
	}
	s, err := c.schema(openapiURL + "#" + ptr)
	if err != nil {
		t.Fatalf("compile %s: %v", ptr, err)
	}
	if err := validate(s, body); err != nil {
		t.Fatalf("%s %s -> %d violates the contract: %v\n%s", method, pathTemplate, status, err, body)
	}
}

// responsePointer returns the JSON pointer of the response schema, following
// a components/responses $ref.
func (c *Contracts) responsePointer(method, pathTemplate string, status int) (string, error) {
	op, ok := dig(c.openapi, "paths", pathTemplate, strings.ToLower(method))
	if !ok {
		return "", fmt.Errorf("operation not in openapi.yaml")
	}
	code := strconv.Itoa(status)
	resp, ok := dig(op, "responses", code)
	if !ok {
		return "", fmt.Errorf("status %d is not a documented response", status)
	}
	base := "/paths/" + esc(pathTemplate) + "/" + strings.ToLower(method) + "/responses/" + code
	if ref, ok := resp.(map[string]any)["$ref"].(string); ok {
		base = strings.TrimPrefix(ref, "#")
	}
	return base + "/content/application~1json/schema", nil
}

func dig(v any, keys ...string) (any, bool) {
	for _, k := range keys {
		m, ok := v.(map[string]any)
		if !ok {
			return nil, false
		}
		if v, ok = m[k]; !ok {
			return nil, false
		}
	}
	return v, true
}

func esc(s string) string { return strings.ReplaceAll(strings.ReplaceAll(s, "~", "~0"), "/", "~1") }

// Examples returns contracts/mqtt/examples/<valid|invalid>/<prefix>*.json.
func (c *Contracts) Examples(t testing.TB, kind, prefix string) map[string][]byte {
	t.Helper()
	files, err := filepath.Glob(filepath.Join(c.Dir, "mqtt", "examples", kind, prefix+"*.json"))
	if err != nil || len(files) == 0 {
		t.Fatalf("no %s examples for %q", kind, prefix)
	}
	out := map[string][]byte{}
	for _, f := range files {
		b, err := os.ReadFile(f)
		if err != nil {
			t.Fatal(err)
		}
		out[filepath.Base(f)] = b
	}
	return out
}
