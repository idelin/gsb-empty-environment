package quorum

import (
	"fmt"
	"time"
)

const xDeathHeader = "x-death"

func cloneMessage(in Message) Message {
	out := in
	out.Body = append([]byte(nil), in.Body...)
	out.Headers = cloneHeaders(in.Headers)
	out.XDeath = cloneDeaths(in.XDeath)
	if len(out.XDeath) == 0 && out.Headers != nil {
		out.XDeath = deathsFromHeader(out.Headers[xDeathHeader])
	}
	if len(out.XDeath) > 0 {
		if out.Headers == nil {
			out.Headers = make(Headers)
		}
		out.Headers[xDeathHeader] = cloneDeaths(out.XDeath)
	}
	return out
}

func cloneHeaders(in Headers) Headers {
	if in == nil {
		return nil
	}
	out := make(Headers, len(in))
	for key, value := range in {
		out[key] = cloneHeaderValue(value)
	}
	return out
}

func cloneHeaderValue(value any) any {
	switch typed := value.(type) {
	case []byte:
		return append([]byte(nil), typed...)
	case []Death:
		return cloneDeaths(typed)
	case []map[string]any:
		out := make([]map[string]any, len(typed))
		for i := range typed {
			out[i] = make(map[string]any, len(typed[i]))
			for key, item := range typed[i] {
				out[i][key] = cloneHeaderValue(item)
			}
		}
		return out
	case []any:
		out := make([]any, len(typed))
		for i := range typed {
			out[i] = cloneHeaderValue(typed[i])
		}
		return out
	case map[string]any:
		out := make(map[string]any, len(typed))
		for key, item := range typed {
			out[key] = cloneHeaderValue(item)
		}
		return out
	default:
		return value
	}
}

func cloneDeaths(in []Death) []Death {
	if in == nil {
		return nil
	}
	out := make([]Death, len(in))
	for i := range in {
		out[i] = in[i]
		out[i].RoutingKeys = append([]string(nil), in[i].RoutingKeys...)
	}
	return out
}

func messageSize(msg Message) int64 {
	if msg.SizeBytes > 0 {
		return msg.SizeBytes
	}
	return int64(len(msg.Body))
}

func prepareMessage(msg Message, index Index, now time.Time, defaultTTL time.Duration, resetExpiry bool) Message {
	out := cloneMessage(msg)
	out.Index = index
	out.DeliveryCount = 0
	if out.ID == "" {
		out.ID = fmt.Sprintf("message-%d", uint64(index))
	}
	if out.TTL == 0 {
		out.TTL = defaultTTL
	}
	if out.TTL > 0 && (resetExpiry || out.ExpiresAt.IsZero()) {
		out.ExpiresAt = now.Add(out.TTL)
	}
	if out.XDeath != nil {
		if out.Headers == nil {
			out.Headers = make(Headers)
		}
		out.Headers[xDeathHeader] = cloneDeaths(out.XDeath)
	}
	return out
}

func mergeDeath(deaths []Death, add Death) []Death {
	if add.Count == 0 {
		add.Count = 1
	}
	out := cloneDeaths(deaths)
	for i := range out {
		if out[i].Queue == add.Queue && out[i].Reason == add.Reason {
			out[i].Count += add.Count
			out[i].Time = add.Time
			out[i].Exchange = add.Exchange
			out[i].RoutingKeys = append([]string(nil), add.RoutingKeys...)
			return out
		}
	}
	return append([]Death{add}, out...)
}

func deathsFromHeader(value any) []Death {
	switch typed := value.(type) {
	case nil:
		return nil
	case []Death:
		return cloneDeaths(typed)
	case []map[string]any:
		out := make([]Death, 0, len(typed))
		for _, entry := range typed {
			out = append(out, deathFromMap(entry))
		}
		return out
	case []any:
		out := make([]Death, 0, len(typed))
		for _, item := range typed {
			if entry, ok := item.(map[string]any); ok {
				out = append(out, deathFromMap(entry))
			}
		}
		return out
	case map[string]any:
		return []Death{deathFromMap(typed)}
	default:
		return nil
	}
}

func deathFromMap(entry map[string]any) Death {
	death := Death{
		Queue:       stringValue(entry["queue"]),
		Reason:      DeathReason(stringValue(entry["reason"])),
		Exchange:    stringValue(entry["exchange"]),
		RoutingKeys: stringSliceValue(entry["routing-keys"]),
	}
	switch count := entry["count"].(type) {
	case uint64:
		death.Count = count
	case uint:
		death.Count = uint64(count)
	case int:
		if count > 0 {
			death.Count = uint64(count)
		}
	case int64:
		if count > 0 {
			death.Count = uint64(count)
		}
	case float64:
		if count > 0 {
			death.Count = uint64(count)
		}
	}
	if death.Count == 0 {
		death.Count = 1
	}
	switch stamp := entry["time"].(type) {
	case time.Time:
		death.Time = stamp
	case string:
		if parsed, err := time.Parse(time.RFC3339Nano, stamp); err == nil {
			death.Time = parsed
		}
	}
	return death
}

func stringValue(value any) string {
	if str, ok := value.(string); ok {
		return str
	}
	if value == nil {
		return ""
	}
	return fmt.Sprint(value)
}

func stringSliceValue(value any) []string {
	switch typed := value.(type) {
	case []string:
		return append([]string(nil), typed...)
	case []any:
		out := make([]string, 0, len(typed))
		for _, item := range typed {
			out = append(out, stringValue(item))
		}
		return out
	case string:
		return []string{typed}
	default:
		return nil
	}
}
