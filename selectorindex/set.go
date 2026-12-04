package selectorindex

import "sort"

type stringSet map[string]struct{}

func newStringSet(keys ...string) stringSet {
	set := make(stringSet, len(keys))
	for _, key := range keys {
		set[key] = struct{}{}
	}
	return set
}

func (s stringSet) add(key string) {
	if s == nil {
		return
	}
	s[key] = struct{}{}
}

func (s stringSet) has(key string) bool {
	if s == nil {
		return false
	}
	_, ok := s[key]
	return ok
}

func (s stringSet) remove(key string) {
	if s == nil {
		return
	}
	delete(s, key)
}

func (s stringSet) clone() stringSet {
	result := make(stringSet, len(s))
	for key := range s {
		result[key] = struct{}{}
	}
	return result
}

func unionStringSets(sets ...stringSet) stringSet {
	result := make(stringSet)
	for _, set := range sets {
		for key := range set {
			result[key] = struct{}{}
		}
	}
	return result
}

func intersectStringSets(a, b stringSet) stringSet {
	result := make(stringSet)
	if len(a) > len(b) {
		a, b = b, a
	}
	for key := range a {
		if b.has(key) {
			result[key] = struct{}{}
		}
	}
	return result
}

func setToSortedSlice(set stringSet) []string {
	result := make([]string, 0, len(set))
	for key := range set {
		result = append(result, key)
	}
	sort.Strings(result)
	return result
}
