package syslog

import "time"

func parseTimestamp(value string) (time.Time, error) {
	if value == "-" {
		return time.Time{}, nil
	}
	return time.Parse(time.RFC3339Nano, value)
}
