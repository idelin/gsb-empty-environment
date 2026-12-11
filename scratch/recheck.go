package main

import (
	"fmt"
	"regexp"
	"time"
)

func main() {
	for _, p := range []string{`a|ab`, `(a+)+b`, `a*`, `(a|aa)+`, `.*`, `[a-z]+`, `a.c`, `(?:ab|cd)`} {
		re, err := regexp.Compile(p)
		if err != nil {
			fmt.Println(p, "ERR", err)
			continue
		}
		for _, s := range []string{"ab", "aaaaab", "aaaa", ""} {
			loc := re.FindStringIndex(s)
			fmt.Printf("%q on %q => %v\n", p, s, loc)
		}
	}
	n := 20_000_000
	b := make([]byte, n)
	for i := range b {
		b[i] = 'a'
	}
	b[n-1] = 'b'
	p := `(a+)+b`
	re := regexp.MustCompile(p)
	t := time.Now()
	loc := re.FindIndex(b)
	fmt.Println("adversarial", loc, time.Since(t))
	t = time.Now()
	cnt := 0
	for i := 0; i < 100; i++ {
		if re.Match(b) {
			cnt++
		}
	}
	fmt.Println("100 match", time.Since(t), cnt)
}
