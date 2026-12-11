package main

import (
	"fmt"
	"os"
	"regexp"
	"strconv"
	"time"
)

func main() {
	mb, _ := strconv.Atoi(os.Getenv("NMB"))
	if mb == 0 {
		mb = 50
	}
	rules, _ := strconv.Atoi(os.Getenv("RULES"))
	if rules == 0 {
		rules = 5000
	}
	n := mb * 1024 * 1024
	base := []byte("2026-12-12 03:00:00 INFO host-12 user=alice error_code=404 path=/api/v1/users/12345 timeout=30ms message=connection reset by peer token=RULE_0001_abcdefgh payload=00000000000000000000000000000000\n")
	data := make([]byte, n)
	for i := 0; i < n; i += len(base) {
		copy(data[i:], base)
	}

	patterns := make([]string, rules)
	for i := 0; i < rules; i++ {
		k := i % 10
		switch k {
		case 0:
			patterns[i] = fmt.Sprintf(`RULE_%04d_[A-Za-z0-9]{8}`, i)
		case 1:
			patterns[i] = `(?:error|ERROR|warn|WARN)[^\n]{0,120}?timeout`
		case 2:
			patterns[i] = `\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}`
		case 3:
			patterns[i] = fmt.Sprintf(`user=[a-zA-Z0-9_.-]+ code=%d+`, 400+i%100)
		case 4:
			patterns[i] = `[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}`
		case 5:
			patterns[i] = `path=/api/v[0-9]+/users/[0-9]+`
		case 6:
			patterns[i] = `(connection|timeout|reset|refused)[^\n]{0,80}`
		case 7:
			patterns[i] = `token=RULE_[0-9]{4}_[A-Za-z]{8}`
		case 8:
			patterns[i] = `(?i)(?:password|secret|token)\s*[=:]\s*[^\s,;]+`
		default:
			patterns[i] = `[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}`
		}
	}
	rxs := make([]*regexp.Regexp, rules)
	t0 := time.Now()
	for i, p := range patterns {
		rxs[i] = regexp.MustCompile(p)
	}
	fmt.Println("compile", time.Since(t0))

	t0 = time.Now()
	totalHits := 0
	for _, rx := range rxs {
		pos := 0
		for pos <= len(data) {
			loc := rx.FindIndex(data[pos:])
			if loc == nil {
				break
			}
			s := pos + loc[0]
			e := pos + loc[1]
			totalHits++
			if e == s {
				pos = s + 1
			} else {
				pos = e
			}
		}
	}
	elapsed := time.Since(t0)
	fmt.Printf("scan mb=%d rules=%d hits=%d elapsed=%v throughput=%.1f MB/s aggregate-rule-scan=%.1f GB/s\n", mb, rules, totalHits, elapsed, float64(n)/elapsed.Seconds()/1e6, float64(n*rules)/elapsed.Seconds()/1e9)
}
