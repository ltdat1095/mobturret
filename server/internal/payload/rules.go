package payload

import (
	"encoding/json"
	"errors"
	"fmt"
	"math"
	"regexp"
	"slices"
	"sort"
	"strconv"
	"unicode/utf8"
)

// rule validates one decoded JSON value (numbers as json.Number) and returns
// its sanitized form: objects keep only known keys, integers are normalized.
type rule func(v any) (any, error)

func object(fields map[string]rule, required ...string) rule {
	return func(v any) (any, error) {
		m, ok := v.(map[string]any)
		if !ok {
			return nil, errors.New("must be an object")
		}
		for _, k := range required {
			if _, ok := m[k]; !ok {
				return nil, fmt.Errorf("%s: required", k)
			}
		}
		keys := make([]string, 0, len(fields))
		for k := range fields {
			keys = append(keys, k)
		}
		sort.Strings(keys) // deterministic error messages
		out := make(map[string]any, len(fields))
		for _, k := range keys {
			fv, ok := m[k]
			if !ok {
				continue // unknown keys in m are dropped (consumers are tolerant)
			}
			s, err := fields[k](fv)
			if err != nil {
				return nil, fmt.Errorf("%s: %w", k, err)
			}
			out[k] = s
		}
		return out, nil
	}
}

func array(maxItems int, item rule) rule {
	return func(v any) (any, error) {
		a, ok := v.([]any)
		if !ok {
			return nil, errors.New("must be an array")
		}
		if maxItems >= 0 && len(a) > maxItems {
			return nil, fmt.Errorf("at most %d items", maxItems)
		}
		out := make([]any, len(a))
		for i, e := range a {
			s, err := item(e)
			if err != nil {
				return nil, fmt.Errorf("[%d]: %w", i, err)
			}
			out[i] = s
		}
		return out, nil
	}
}

func integer(min, max int64) rule {
	return func(v any) (any, error) {
		n, ok := v.(json.Number)
		if !ok {
			return nil, errors.New("must be an integer")
		}
		i, err := strconv.ParseInt(string(n), 10, 64)
		if err != nil {
			// JSON Schema: 1.0 is an integer.
			f, ferr := strconv.ParseFloat(string(n), 64)
			if ferr != nil || f != math.Trunc(f) || f < math.MinInt64 || f > math.MaxInt64 {
				return nil, errors.New("must be an integer")
			}
			i = int64(f)
		}
		if i < min || i > max {
			return nil, fmt.Errorf("must be in [%d, %d]", min, max)
		}
		return json.Number(strconv.FormatInt(i, 10)), nil
	}
}

func boolean() rule {
	return func(v any) (any, error) {
		if _, ok := v.(bool); !ok {
			return nil, errors.New("must be a boolean")
		}
		return v, nil
	}
}

func str(minLen, maxLen int) rule {
	return func(v any) (any, error) {
		s, ok := v.(string)
		if !ok {
			return nil, errors.New("must be a string")
		}
		if n := utf8.RuneCountInString(s); n < minLen || n > maxLen {
			return nil, fmt.Errorf("length must be in [%d, %d]", minLen, maxLen)
		}
		return s, nil
	}
}

func pattern(re *regexp.Regexp) rule {
	return func(v any) (any, error) {
		s, ok := v.(string)
		if !ok || !re.MatchString(s) {
			return nil, fmt.Errorf("must match %s", re)
		}
		return s, nil
	}
}

func enum(vals ...string) rule {
	return func(v any) (any, error) {
		s, ok := v.(string)
		if !ok || !slices.Contains(vals, s) {
			return nil, fmt.Errorf("must be one of %v", vals)
		}
		return s, nil
	}
}

func nullable(r rule) rule {
	return func(v any) (any, error) {
		if v == nil {
			return nil, nil
		}
		return r(v)
	}
}
