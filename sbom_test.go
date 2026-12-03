package sbomguard

import (
	"fmt"
	"strings"
	"testing"
)

const validSHA256 = "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08"

const validSPDX = `{
  "spdxVersion": "SPDX-2.3",
  "SPDXID": "SPDXRef-DOCUMENT",
  "name": "payments-service",
  "documentDescribes": ["SPDXRef-root"],
  "packages": [
    {
      "SPDXID": "SPDXRef-root",
      "name": "payments",
      "versionInfo": "1.0.0",
      "externalRefs": [
        {"referenceType": "purl", "referenceLocator": "pkg:generic/acme/payments@1.0.0"}
      ],
      "checksums": [{"algorithm": "SHA256", "checksumValue": "` + validSHA256 + `"}],
      "licenseConcluded": "MIT",
      "licenseDeclared": "MIT"
    },
    {
      "SPDXID": "SPDXRef-lib",
      "name": "demo-lib",
      "versionInfo": "2.1.0",
      "externalRefs": [
        {"referenceType": "purl", "referenceLocator": "pkg:generic/acme/demo-lib@2.1.0"},
        {"referenceType": "cpe23Type", "referenceLocator": "cpe:2.3:a:acme:demo-lib:2.1.0:*:*:*:*:*:*:*"}
      ],
      "checksums": [{"algorithm": "SHA-256", "checksumValue": "` + validSHA256 + `"}],
      "licenseConcluded": "Apache-2.0 OR MIT"
    }
  ],
  "relationships": [
    {
      "spdxElementId": "SPDXRef-DOCUMENT",
      "relationshipType": "DESCRIBES",
      "relatedSpdxElement": "SPDXRef-root"
    },
    {
      "spdxElementId": "SPDXRef-root",
      "relationshipType": "DEPENDS_ON",
      "relatedSpdxElement": "SPDXRef-lib"
    }
  ]
}`

const validCycloneDX = `{
  "bomFormat": "CycloneDX",
  "specVersion": "1.5",
  "version": 1,
  "metadata": {
    "component": {
      "type": "application",
      "bom-ref": "root",
      "name": "gateway",
      "version": "1.0.0",
      "purl": "pkg:generic/acme/gateway@1.0.0"
    }
  },
  "components": [
    {
      "type": "library",
      "bom-ref": "lib-a",
      "name": "demo-lib",
      "version": "2.1.0",
      "purl": "pkg:generic/acme/demo-lib@2.1.0",
      "cpe": "cpe:2.3:a:acme:demo-lib:2.1.0:*:*:*:*:*:*:*",
      "hashes": [{"alg": "SHA-256", "content": "` + validSHA256 + `"}],
      "licenses": [{"expression": "Apache-2.0 AND MIT"}]
    }
  ],
  "dependencies": [
    {"ref": "root", "dependsOn": ["lib-a"]},
    {"ref": "lib-a", "dependsOn": []}
  ]
}`

func TestValidSPDXAndCycloneDX(t *testing.T) {
	t.Parallel()
	for name, document := range map[string]string{
		"spdx":      validSPDX,
		"cyclonedx": validCycloneDX,
	} {
		name, document := name, document
		t.Run(name, func(t *testing.T) {
			t.Parallel()
			report := InspectSBOM([]byte(document), Policy{})
			if !report.Valid {
				t.Fatalf("expected valid report, findings: %#v", report.Findings)
			}
			if report.Components != 2 {
				t.Fatalf("components = %d, want 2", report.Components)
			}
			if report.Edges != 1 {
				t.Fatalf("edges = %d, want 1", report.Edges)
			}
		})
	}
}

func TestShadowKeysAnyDepthAndCaseNormalization(t *testing.T) {
	t.Parallel()
	cases := map[string]string{
		"exact": `{
			"bomFormat":"CycloneDX","specVersion":"1.5",
			"metadata":{"component":{"bom-ref":"root","name":"safe","name":"evil"}}
		}`,
		"case": `{
			"bomFormat":"CycloneDX","specVersion":"1.5",
			"metadata":{"component":{"bom-ref":"root","name":"safe","Name":"evil"}}
		}`,
		"nested": `{
			"bomFormat":"CycloneDX","specVersion":"1.5",
			"metadata":{"component":{"bom-ref":"root","name":"safe","properties":[{"value":"a","VALUE":"b"}]}}
		}`,
	}
	for name, document := range cases {
		report := InspectSBOM([]byte(document), Policy{})
		if report.Valid {
			t.Fatalf("%s: duplicate key was accepted", name)
		}
		if len(report.FindingsByCode(CodeJSONDuplicateKey)) == 0 {
			t.Fatalf("%s: expected %s, got %#v", name, CodeJSONDuplicateKey, report.Findings)
		}
	}
}

func TestBidiAndTrailingData(t *testing.T) {
	t.Parallel()
	bidi := strings.Replace(validCycloneDX, `"name": "gateway"`, `"name": "gate\u202Eway"`, 1)
	report := InspectSBOM([]byte(bidi), Policy{})
	if report.Valid || len(report.FindingsByCode(CodeJSONBidiControl)) == 0 {
		t.Fatalf("BiDi payload accepted: %#v", report.Findings)
	}

	report = InspectSBOM([]byte(validCycloneDX+" trailing"), Policy{})
	if report.Valid || len(report.FindingsByCode(CodeJSONTrailingData)) == 0 {
		t.Fatalf("trailing data accepted: %#v", report.Findings)
	}
}

func TestDepthLimit(t *testing.T) {
	t.Parallel()
	if findings := preflightJSON([]byte(`{"a":{"b":1}}`), 2); len(findings) != 0 {
		t.Fatalf("object at exact depth limit was rejected: %#v", findings)
	}
	if findings := preflightJSON([]byte(`{"a":{"b":{"c":1}}}`), 2); len(findings) == 0 ||
		len(findingsByCode(findings, CodeJSONDepthExceeded)) == 0 {
		t.Fatalf("object beyond depth limit was accepted: %#v", findings)
	}
	deep := `{"bomFormat":"CycloneDX","specVersion":"1.5","x":[[[[[[[[[[1]]]]]]]]]]}`
	report := InspectSBOM([]byte(deep), Policy{MaxDepth: 5})
	if report.Valid || len(report.FindingsByCode(CodeJSONDepthExceeded)) == 0 {
		t.Fatalf("depth limit not enforced: %#v", report.Findings)
	}
}

func findingsByCode(findings []Finding, code string) []Finding {
	var matched []Finding
	for _, finding := range findings {
		if finding.Code == code {
			matched = append(matched, finding)
		}
	}
	return matched
}

func TestCycloneDXDependencyCycle(t *testing.T) {
	t.Parallel()
	document := `{
	  "bomFormat":"CycloneDX","specVersion":"1.5",
	  "metadata":{"component":{"bom-ref":"root","name":"root"}},
	  "components":[{"bom-ref":"a","name":"a"}],
	  "dependencies":[
	    {"ref":"root","dependsOn":["a"]},
	    {"ref":"a","dependsOn":["root"]}
	  ]
	}`
	report := InspectSBOM([]byte(document), Policy{})
	cycles := report.FindingsByCode(CodeDependencyCycle)
	if report.Valid || len(cycles) == 0 {
		t.Fatalf("cycle not detected: %#v", report.Findings)
	}
	if !strings.Contains(cycles[0].Evidence, "root -> a -> root") &&
		!strings.Contains(cycles[0].Evidence, "a -> root -> a") {
		t.Fatalf("cycle path is not exact: %q", cycles[0].Evidence)
	}
}

func TestSPDXInverseRelationshipIsNotCycle(t *testing.T) {
	t.Parallel()
	document := strings.Replace(validSPDX,
		`{"spdxElementId":"SPDXRef-root","relationshipType":"DEPENDS_ON","relatedSpdxElement":"SPDXRef-lib"}`,
		`{"spdxElementId":"SPDXRef-root","relationshipType":"DEPENDS_ON","relatedSpdxElement":"SPDXRef-lib"},
		 {"spdxElementId":"SPDXRef-lib","relationshipType":"DEPENDENCY_OF","relatedSpdxElement":"SPDXRef-root"}`, 1)
	report := InspectSBOM([]byte(document), Policy{})
	if !report.Valid {
		t.Fatalf("inverse relationship misclassified as cycle: %#v", report.Findings)
	}
}

func TestOrphanAndDanglingEdges(t *testing.T) {
	t.Parallel()
	orphan := `{
	  "bomFormat":"CycloneDX","specVersion":"1.5",
	  "metadata":{"component":{"bom-ref":"root","name":"root"}},
	  "components":[
	    {"bom-ref":"reachable","name":"ok"},
	    {"bom-ref":"hidden","name":"evil"}
	  ],
	  "dependencies":[{"ref":"root","dependsOn":["reachable"]}]
	}`
	report := InspectSBOM([]byte(orphan), Policy{})
	if report.Valid || len(report.FindingsByCode(CodeOrphanComponent)) == 0 {
		t.Fatalf("orphan not detected: %#v", report.Findings)
	}

	dangling := strings.Replace(validCycloneDX, `"dependsOn": []`, `"dependsOn": ["missing"]`, 1)
	report = InspectSBOM([]byte(dangling), Policy{})
	if report.Valid || len(report.FindingsByCode(CodeDanglingEdge)) == 0 {
		t.Fatalf("dangling edge not detected: %#v", report.Findings)
	}
}

func TestIdentifierUniquenessAndRootConsistency(t *testing.T) {
	t.Parallel()
	duplicateID := `{
	  "bomFormat":"CycloneDX","specVersion":"1.5",
	  "metadata":{"component":{"bom-ref":"root","name":"root"}},
	  "components":[
	    {"bom-ref":"dup","name":"first"},
	    {"bom-ref":"dup","name":"second"}
	  ],
	  "dependencies":[{"ref":"root","dependsOn":["dup"]}]
	}`
	report := InspectSBOM([]byte(duplicateID), Policy{})
	if report.Valid || len(report.FindingsByCode(CodeDuplicateComponentID)) == 0 {
		t.Fatalf("duplicate bom-ref not detected: %#v", report.Findings)
	}

	mismatch := `{
	  "spdxVersion":"SPDX-2.3","SPDXID":"SPDXRef-DOCUMENT",
	  "documentDescribes":["SPDXRef-root"],
	  "packages":[
	    {"SPDXID":"SPDXRef-root","name":"root"},
	    {"SPDXID":"SPDXRef-other","name":"other"}
	  ],
	  "relationships":[
	    {"spdxElementId":"SPDXRef-DOCUMENT","relationshipType":"DESCRIBES","relatedSpdxElement":"SPDXRef-other"}
	  ]
	}`
	report = InspectSBOM([]byte(mismatch), Policy{})
	if report.Valid || len(report.FindingsByCode(CodeRootDeclarationMismatch)) == 0 {
		t.Fatalf("root declaration mismatch not detected: %#v", report.Findings)
	}
}

func TestPURLConfusion(t *testing.T) {
	t.Parallel()
	cases := []struct {
		name string
		purl string
		code string
	}{
		{"encoded unreserved", "pkg:generic/acme/%64emo@1.0", CodePURLEncodedUnreserved},
		{"subpath traversal", "pkg:generic/acme/demo@1.0#../etc/passwd", CodePURLTraversal},
		{"duplicate qualifier", "pkg:generic/acme/demo@1.0?arch=amd64&arch=x86_64", CodePURLDuplicateQualifier},
		{"encoded bidi", "pkg:generic/acme/%E2%80%AEevil@1.0", CodePURLInvalid},
		{"encoded separator", "pkg:generic/acme/demo%2Fevil@1.0", CodePURLEncodedSeparator},
		{"literal backslash", `pkg:generic/acme/demo\evil@1.0`, CodePURLEncodedSeparator},
		{"bad type", "pkg:malware/acme/demo@1.0", CodePURLInvalidType},
		{"namespace at", "pkg:generic/acme@1/demo@2.0", CodePURLInvalid},
	}
	for _, test := range cases {
		test := test
		t.Run(test.name, func(t *testing.T) {
			t.Parallel()
			document := purlCDX(test.purl)
			report := InspectSBOM([]byte(document), Policy{})
			if report.Valid || len(report.FindingsByCode(test.code)) == 0 {
				t.Fatalf("%s: expected %s, got %#v", test.name, test.code, report.Findings)
			}
		})
	}

	for _, purl := range []string{
		"pkg:npm/%40angular/core@17.0.0",
		"pkg:maven/org.apache/log4j-core@2.17.1?type=jar",
		"pkg:golang/github.com/gin-gonic/gin@v1.9.0",
	} {
		report := InspectSBOM([]byte(purlCDX(purl)), Policy{})
		if !report.Valid {
			t.Fatalf("valid PURL %q rejected: %#v", purl, report.Findings)
		}
	}
}

func TestCPEAttacks(t *testing.T) {
	t.Parallel()
	cases := []struct {
		Code string
		CPE  string
	}{
		{CodeCPEAllWildcards, "cpe:2.3:*:*:*:*:*:*:*:*:*:*:*"},
		{CodeCPEWildcard, "cpe:2.3:a:*:*:1.0:*:*:*:*:*:*:*"},
		{CodeCPEWildcard, "cpe:2.3:a:acme:*:1.0:*:*:*:*:*:*:*"},
		{CodeCPEUnescapedColon, "cpe:2.3:a:acme:demo:1:0:*:*:*:*:*:*:*"},
	}
	for _, test := range cases {
		document := cpeCDX("pkg:generic/acme/demo@1.0", test.CPE)
		report := InspectSBOM([]byte(document), Policy{})
		if report.Valid || len(report.FindingsByCode(test.Code)) == 0 {
			t.Fatalf("%s: expected code, got %#v", test.Code, report.Findings)
		}
	}
}

func TestPURLCPEConflict(t *testing.T) {
	t.Parallel()
	document := cpeCDX("pkg:generic/acme/demo@1.0", "cpe:2.3:a:evilcorp:totally-different:1.0:*:*:*:*:*:*:*")
	report := InspectSBOM([]byte(document), Policy{})
	if report.Valid || len(report.FindingsByCode(CodePURLCPEConflict)) == 0 {
		t.Fatalf("conflict not detected: %#v", report.Findings)
	}
}

func TestValidCPEWithEscapedColon(t *testing.T) {
	t.Parallel()
	document := cpeCDX("pkg:generic/acme/demo@1.0", `cpe:2.3:a:acme:demo:1.0\:beta:*:*:*:*:*:*:*`)
	report := InspectSBOM([]byte(document), Policy{})
	if !report.Valid {
		t.Fatalf("escaped-colon CPE rejected: %#v", report.Findings)
	}
}

func TestHashValidation(t *testing.T) {
	t.Parallel()
	cases := []struct {
		alg  string
		hash string
		code string
	}{
		{"SHA-256", strings.Repeat("a", 63), CodeHashLength},
		{"SHA-256", strings.Repeat("0", 64), CodeHashAllZero},
		{"SHA-256", strings.Repeat("z", 64), CodeHashHex},
		{"MD5", strings.Repeat("a", 32), CodeHashWeak},
	}
	for _, test := range cases {
		document := hashCDX(test.alg, test.hash)
		report := InspectSBOM([]byte(document), Policy{})
		if report.Valid || len(report.FindingsByCode(test.code)) == 0 {
			t.Fatalf("%s/%s: expected %s, got %#v", test.alg, test.hash, test.code, report.Findings)
		}
	}
	report := InspectSBOM([]byte(hashCDX("MD5", strings.Repeat("a", 32))), Policy{AllowWeakHashes: true})
	if !report.Valid {
		t.Fatalf("AllowWeakHashes did not permit MD5: %#v", report.Findings)
	}
}

func TestLicenseValidationAndPolicy(t *testing.T) {
	t.Parallel()
	document := strings.Replace(validCycloneDX, `"Apache-2.0 AND MIT"`, `"Apache-2.0 AND"`, 1)
	report := InspectSBOM([]byte(document), Policy{})
	if report.Valid || len(report.FindingsByCode(CodeLicenseInvalid)) == 0 {
		t.Fatalf("malformed license accepted: %#v", report.Findings)
	}

	document = strings.Replace(validCycloneDX, `"Apache-2.0 AND MIT"`, `"Apache-2.0"`, 1)
	report = InspectSBOM([]byte(document), Policy{AllowedLicenses: []string{"MIT"}})
	if report.Valid || len(report.FindingsByCode(CodeLicenseDenied)) == 0 {
		t.Fatalf("license allow-list not enforced: %#v", report.Findings)
	}

	document = strings.Replace(validCycloneDX, `"Apache-2.0 AND MIT"`,
		`"MIT AND (Apache-2.0 OR BSD-3-Clause)"`, 1)
	report = InspectSBOM([]byte(document), Policy{})
	if !report.Valid {
		t.Fatalf("valid nested license expression rejected: %#v", report.Findings)
	}

	document = strings.Replace(validCycloneDX,
		`"licenses": [{"expression": "Apache-2.0 AND MIT"}]`,
		`"licenses": [{"license": {"name": "Project-Proprietary"}}]`, 1)
	report = InspectSBOM([]byte(document), Policy{AllowedLicenses: []string{"MIT"}})
	if report.Valid || len(report.FindingsByCode(CodeLicenseDenied)) == 0 {
		t.Fatalf("license name bypassed allow-list: %#v", report.Findings)
	}
}

func purlCDX(purl string) string {
	return fmt.Sprintf(`{
	  "bomFormat":"CycloneDX","specVersion":"1.5",
	  "metadata":{"component":{"bom-ref":"root","name":"root","purl":%q}},
	  "dependencies":[]
	}`, purl)
}

func cpeCDX(purl, cpe string) string {
	return fmt.Sprintf(`{
	  "bomFormat":"CycloneDX","specVersion":"1.5",
	  "metadata":{"component":{"bom-ref":"root","name":"root","purl":%q,"cpe":%q}},
	  "dependencies":[]
	}`, purl, cpe)
}

func hashCDX(algorithm, content string) string {
	return fmt.Sprintf(`{
	  "bomFormat":"CycloneDX","specVersion":"1.5",
	  "metadata":{"component":{"bom-ref":"root","name":"root","hashes":[{"alg":%q,"content":%q}]}},
	  "dependencies":[]
	}`, algorithm, content)
}
