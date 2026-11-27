package mosquitto

import (
	"encoding/base64"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// Reference line produced by `mosquitto_passwd -b` from eclipse-mosquitto:2.0.21.
const refLine = "alice:$7$101$WaS5DxG9YaC31QeF$qjU9hndiV9D6B16qGqJ2IBBi0bIut9+cbynyKaxFFQrdqdgKcA7H4TFY57MuFHf3OmD6WTQOQNLpZngbjE+IcQ=="

func TestHashMatchesMosquittoPasswd(t *testing.T) {
	parts := strings.Split(strings.TrimPrefix(refLine, "alice:"), "$")
	salt, err := base64.StdEncoding.DecodeString(parts[3])
	if err != nil {
		t.Fatal(err)
	}
	got, err := hashWithSalt("s3cret-pass", salt, 101)
	if err != nil {
		t.Fatal(err)
	}
	if want := strings.TrimPrefix(refLine, "alice:"); got != want {
		t.Fatalf("hash mismatch\n got %s\nwant %s", got, want)
	}
}

func TestSetPasswordUpsert(t *testing.T) {
	path := filepath.Join(t.TempDir(), "passwd")
	for _, u := range []string{"a", "b", "a"} {
		if err := SetPassword(path, u, "pw-"+u); err != nil {
			t.Fatal(err)
		}
	}
	b, _ := os.ReadFile(path)
	lines := strings.Split(strings.TrimSpace(string(b)), "\n")
	if len(lines) != 2 || !strings.HasPrefix(lines[0], "b:$7$101$") || !strings.HasPrefix(lines[1], "a:$7$101$") {
		t.Fatalf("unexpected file:\n%s", b)
	}
	if err := RemoveUser(path, "b"); err != nil {
		t.Fatal(err)
	}
	if b, _ := os.ReadFile(path); strings.Contains(string(b), "b:") {
		t.Fatalf("b not removed:\n%s", b)
	}
	if err := SetPassword(path, "bad:user", "x"); err == nil {
		t.Fatal("expected error for ':' in username")
	}
}
