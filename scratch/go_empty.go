package main

import (
	"fmt"
	"regexp"
)

func main() {
	for _, p := range []string{`a?|b`, `a?|b`, `[Caa]?|(b|c+[abc]{0,2})`, `a*`} {
		for _, d := range []string{"b", "ab", "\n0ba0AC", "aaa"} {
			re := regexp.MustCompile(p)
			fmt.Printf("%q %q FindAll=%v\n", p, d, re.FindAllIndex([]byte(d), -1))
		}
	}
}
