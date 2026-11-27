package contracttest

import (
	"net/http"
	"strings"
	"testing"
)

// The validator itself must agree with the fixtures, or contract tests prove nothing.
func TestValidatorAgreesWithExamples(t *testing.T) {
	c := Load(t)
	for _, kind := range []string{"valid", "invalid"} {
		for name, b := range c.Examples(t, kind, "") {
			schema := name[:strings.Index(name, ".")] + ".schema.json"
			err := c.ValidateMQTT(schema, b)
			if kind == "valid" && err != nil {
				t.Errorf("%s/%s rejected: %v", kind, name, err)
			}
			if kind == "invalid" && err == nil {
				t.Errorf("%s/%s accepted", kind, name)
			}
		}
	}
}

func TestResponseSchemas(t *testing.T) {
	c := Load(t)
	c.RequireResponse(t, http.MethodGet, "/healthz", 200, []byte(`{"status":"ok"}`))
	c.RequireResponse(t, http.MethodPost, "/auth/login", 401,
		[]byte(`{"error":{"code":"UNAUTHORIZED","message":"x","request_id":"3f2b8c1e-9a4d-4c6b-8e2f-1a2b3c4d5e6f"}}`))

	// Negative checks: these must not pass.
	for _, b := range []string{
		`{"status":"ok","extra":1}`,
		`{"status":"bad"}`,
	} {
		ptr, _ := c.responsePointer(http.MethodGet, "/healthz", 200)
		s, err := c.schema(openapiURL + "#" + ptr)
		if err != nil {
			t.Fatal(err)
		}
		if validate(s, []byte(b)) == nil {
			t.Errorf("healthz accepted %s", b)
		}
	}
	ptr, _ := c.responsePointer(http.MethodGet, "/turrets/{robot_id}", 200)
	s, err := c.schema(openapiURL + "#" + ptr)
	if err != nil {
		t.Fatal(err)
	}
	// desired.fire is not in the contract.
	bad := `{"robot_id":"3f2b8c1e-9a4d-4c6b-8e2f-1a2b3c4d5e6f","status":"ONLINE","desired":{"v":1,"version":1,"issued_at_ms":1,"mode":"SAFE","armed":false,"fire":true}}`
	if validate(s, []byte(bad)) == nil {
		t.Error("Turret with desired.fire accepted")
	}
	if _, err := c.responsePointer(http.MethodGet, "/turrets", 500); err == nil {
		t.Error("undocumented status accepted")
	}
}
