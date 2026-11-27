// Package mosquitto manages the dev broker's password file (Phase 1 only;
// from Phase 2 robots authenticate to AWS IoT Core with X.509 certs).
package mosquitto

import (
	"bufio"
	"bytes"
	"context"
	"crypto/pbkdf2"
	"crypto/rand"
	"crypto/sha512"
	"encoding/base64"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
)

// Same parameters as `mosquitto_passwd` (2.0.x): PBKDF2-HMAC-SHA512,
// 101 iterations, 12-byte salt, stored as $7$<iter>$<b64 salt>$<b64 hash>.
const (
	iterations = 101
	saltLen    = 12
)

// HashPassword returns a mosquitto `$7$` password hash.
func HashPassword(password string) (string, error) {
	salt := make([]byte, saltLen)
	if _, err := rand.Read(salt); err != nil {
		return "", err
	}
	return hashWithSalt(password, salt, iterations)
}

func hashWithSalt(password string, salt []byte, iter int) (string, error) {
	h, err := pbkdf2.Key(sha512.New, password, salt, iter, sha512.Size)
	if err != nil {
		return "", err
	}
	enc := base64.StdEncoding
	return fmt.Sprintf("$7$%d$%s$%s", iter, enc.EncodeToString(salt), enc.EncodeToString(h)), nil
}

// SetPassword adds or replaces username's entry in the password file
// (created if missing). The file is replaced atomically.
func SetPassword(path, username, password string) error {
	if password == "" {
		return errors.New("empty mosquitto password")
	}
	hash, err := HashPassword(password)
	if err != nil {
		return err
	}
	return rewrite(path, username, username+":"+hash)
}

// RemoveUser deletes username's entry, if any.
func RemoveUser(path, username string) error { return rewrite(path, username, "") }

// rewrite drops username's line and appends newLine (if not empty).
func rewrite(path, username, newLine string) error {
	if username == "" || strings.ContainsAny(username, ":\r\n") {
		return fmt.Errorf("invalid mosquitto username %q", username)
	}
	old, err := os.ReadFile(path)
	if err != nil && !errors.Is(err, os.ErrNotExist) {
		return err
	}
	var out bytes.Buffer
	sc := bufio.NewScanner(bytes.NewReader(old))
	for sc.Scan() {
		line := strings.TrimSpace(sc.Text())
		if line == "" || strings.HasPrefix(line, username+":") {
			continue
		}
		out.WriteString(line + "\n")
	}
	if err := sc.Err(); err != nil {
		return err
	}
	if newLine != "" {
		out.WriteString(newLine + "\n")
	}

	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		return err
	}
	tmp, err := os.CreateTemp(filepath.Dir(path), "passwd.tmp*")
	if err != nil {
		return err
	}
	defer os.Remove(tmp.Name())
	if _, err := tmp.Write(out.Bytes()); err != nil {
		tmp.Close()
		return err
	}
	// CreateTemp makes the file 0600; the broker container runs as another
	// uid (mosquitto, 1883) and must read it on Linux hosts. Dev-only file
	// of PBKDF2 hashes, gitignored.
	if err := tmp.Chmod(0o644); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	return os.Rename(tmp.Name(), path)
}

// Reload runs cmd (e.g. `docker compose kill -s SIGHUP mosquitto`) so the
// broker re-reads the password file. An empty cmd is a no-op.
func Reload(ctx context.Context, cmd string) error {
	args := strings.Fields(cmd)
	if len(args) == 0 {
		return nil
	}
	out, err := exec.CommandContext(ctx, args[0], args[1:]...).CombinedOutput()
	if err != nil {
		return fmt.Errorf("reload mosquitto (%s): %w: %s", cmd, err, bytes.TrimSpace(out))
	}
	return nil
}
