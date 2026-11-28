package mailauth

import "strings"

// publicSuffixes is an embedded, dependency-free subset of the IANA Public
// Suffix List covering the multi-label suffixes most commonly encountered in
// enterprise mail. Single-label TLDs are treated as suffixes by default.
var publicSuffixes = map[string]struct{}{
	"ac.uk": {}, "co.uk": {}, "gov.uk": {}, "ltd.uk": {}, "me.uk": {},
	"net.uk": {}, "org.uk": {}, "plc.uk": {},

	"com.au": {}, "net.au": {}, "org.au": {}, "edu.au": {}, "gov.au": {},
	"asn.au": {}, "id.au": {},

	"com.br": {}, "net.br": {}, "org.br": {}, "gov.br": {},
	"com.cn": {}, "net.cn": {}, "org.cn": {}, "gov.cn": {},
	"com.hk": {}, "net.hk": {}, "org.hk": {}, "gov.hk": {}, "edu.hk": {},
	"com.sg": {}, "net.sg": {}, "org.sg": {}, "gov.sg": {}, "edu.sg": {},
	"com.tw": {}, "net.tw": {}, "org.tw": {}, "gov.tw": {}, "edu.tw": {},
	"com.my": {}, "net.my": {}, "org.my": {}, "gov.my": {},

	"co.jp": {}, "ne.jp": {}, "or.jp": {}, "go.jp": {}, "ac.jp": {},
	"ad.jp": {}, "ed.jp": {}, "gr.jp": {},
	"co.kr": {}, "ne.kr": {}, "or.kr": {}, "go.kr": {}, "ac.kr": {},

	"co.in": {}, "com.in": {}, "net.in": {}, "org.in": {}, "firm.in": {},
	"gen.in": {}, "ind.in": {}, "gov.in": {},
	"co.nz": {}, "net.nz": {}, "org.nz": {}, "govt.nz": {}, "ac.nz": {},
	"co.za": {}, "net.za": {}, "org.za": {}, "gov.za": {}, "ac.za": {},
	"com.mx": {}, "net.mx": {}, "org.mx": {}, "gob.mx": {}, "edu.mx": {},

	"com.ar": {}, "net.ar": {}, "org.ar": {}, "gob.ar": {},
	"com.tr": {}, "net.tr": {}, "org.tr": {}, "gov.tr": {},
	"com.ua": {}, "net.ua": {}, "org.ua": {}, "gov.ua": {},
	"com.ae": {}, "net.ae": {}, "org.ae": {}, "gov.ae": {},
	"com.sa": {}, "net.sa": {}, "org.sa": {}, "gov.sa": {},
	"com.eg": {}, "net.eg": {}, "org.eg": {}, "gov.eg": {},
	"com.ng": {}, "net.ng": {}, "org.ng": {}, "gov.ng": {},
	"co.ke": {}, "com.ke": {}, "net.ke": {}, "org.ke": {}, "go.ke": {},
	"com.gh": {}, "org.gh": {}, "gov.gh": {}, "edu.gh": {},
	"com.pk": {}, "net.pk": {}, "org.pk": {}, "gov.pk": {},
	"com.bd": {}, "net.bd": {}, "org.bd": {}, "gov.bd": {},
	"com.lk": {}, "net.lk": {}, "org.lk": {}, "gov.lk": {},
	"com.np": {}, "net.np": {}, "org.np": {}, "gov.np": {},

	"com.vn": {}, "net.vn": {}, "org.vn": {}, "gov.vn": {},
	"com.ph": {}, "net.ph": {}, "org.ph": {}, "gov.ph": {},
	"com.id": {}, "net.id": {}, "org.id": {}, "go.id": {},
	"com.th": {}, "net.th": {}, "org.th": {}, "go.th": {},

	// Widely used private-section suffixes. Including these prevents a shared
	// hosting tenant from being treated as part of the hosting provider's
	// organizational domain.
	"github.io": {}, "blogspot.com": {}, "wordpress.com": {},
	"azurewebsites.net": {}, "herokuapp.com": {}, "appspot.com": {},
	"pages.dev": {}, "workers.dev": {}, "vercel.app": {}, "netlify.app": {},
	"web.app": {}, "firebaseapp.com": {}, "cloudfront.net": {},
}

// NormalizeDomain lowercases a DNS domain and removes one trailing root dot.
// It returns an empty string for malformed domains.
func NormalizeDomain(domain string) string {
	domain = strings.ToLower(strings.TrimSpace(domain))
	domain = strings.TrimSuffix(domain, ".")
	if !validDomainName(domain) {
		return ""
	}
	return domain
}

// PublicSuffix returns the longest known public suffix for domain.
func PublicSuffix(domain string) string {
	domain = NormalizeDomain(domain)
	if domain == "" {
		return ""
	}
	labels := strings.Split(domain, ".")
	for n := len(labels); n >= 2; n-- {
		candidate := strings.Join(labels[len(labels)-n:], ".")
		if _, ok := publicSuffixes[candidate]; ok {
			return candidate
		}
	}
	return labels[len(labels)-1]
}

// OrganizationalDomain returns the RFC 7489 organizational domain using the
// embedded public suffix rules. It returns the normalized input when the input
// is itself only a public suffix or cannot be normalized.
func OrganizationalDomain(domain string) string {
	normalized := NormalizeDomain(domain)
	if normalized == "" {
		return ""
	}
	suffix := PublicSuffix(normalized)
	suffixLabels := strings.Split(suffix, ".")
	labels := strings.Split(normalized, ".")
	if len(labels) <= len(suffixLabels) {
		return normalized
	}
	start := len(labels) - len(suffixLabels) - 1
	return strings.Join(labels[start:], ".")
}
