package main

import (
	"fmt"
	"regexp"
)

func main() {
	cases := [][]byte{
		{0x00, 'a', 0x80, '\n', 'b'},
		{'a', 'a', 'a', '!'},
	}
	patterns := []string{".", `[\x00-\xff]`, `[\x00-\x7f]`, `[\x80-\xff]`, `\xFF`, `\x00`, "\\d", "\\w", "\\s", "a|ab", "a*?", "a+?", "(a|aa)+", "(?i)A", "[^a]", `\b`, `\A`, `\z`, `$`}
	for _, p := range patterns {
		re, err := regexp.Compile(p)
		if err != nil {
			fmt.Printf("%-12q ERR %v\n", p, err)
			continue
		}
		for _, data := range cases {
			fmt.Printf("%-12q % x => %v\n", p, data, re.FindAllIndex(data, -1))
		}
	}
}
