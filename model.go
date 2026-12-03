package sbomguard

import (
	"fmt"
	"strings"
)

type checksumValue struct {
	Algorithm string
	Value     string
	Path      string
}

type licenseValue struct {
	Value string
	Path  string
	Kind  string
}

type componentNode struct {
	ID        string
	Name      string
	Version   string
	Group     string
	PURLs     []string
	PURLPaths []string
	CPEs      []string
	CPEPaths  []string
	Checksums []checksumValue
	Licenses  []licenseValue
	Path      string
	Kind      string
}

type unifiedGraph struct {
	nodes         map[string]*componentNode
	order         []string
	edges         map[string]map[string]bool
	roots         map[string]bool
	rootPaths     map[string]string
	ids           map[string]string
	parseCount    int
	maxComponents int
}

func newUnifiedGraph(maxComponents int) *unifiedGraph {
	return &unifiedGraph{
		nodes:         make(map[string]*componentNode),
		edges:         make(map[string]map[string]bool),
		roots:         make(map[string]bool),
		rootPaths:     make(map[string]string),
		ids:           make(map[string]string),
		maxComponents: maxComponents,
	}
}

// reserveID registers an identifier without creating a graph node.
func (g *unifiedGraph) reserveID(id, path string, report *Report) bool {
	if id == "" {
		return false
	}
	if previous, exists := g.ids[id]; exists {
		addFinding(report, CodeDuplicateComponentID, SeverityError, path, id,
			fmt.Sprintf("identifier %q is declared more than once", id),
			"first declaration: "+previous)
		return false
	}
	g.ids[id] = path
	return true
}

func (g *unifiedGraph) addNode(node *componentNode, report *Report) bool {
	if node.ID == "" {
		severity := SeverityWarning
		if node.Kind == "package" || node.Kind == "file" || node.Kind == "snippet" {
			severity = SeverityError
		}
		addFinding(report, CodeMissingComponentID, severity, node.Path, "",
			"component has no SPDXID/bom-ref and cannot participate in graph validation", "")
		if node.Name != "" {
			report.Components++
		}
		return false
	}
	g.parseCount++
	if g.parseCount > g.maxComponents {
		if !hasCode(report.Findings, CodeTooManyComponents) {
			addFinding(report, CodeTooManyComponents, SeverityError, node.Path, node.ID,
				fmt.Sprintf("component count exceeds limit %d", g.maxComponents), "")
		}
		return false
	}
	if !g.reserveID(node.ID, node.Path, report) {
		return false
	}
	g.nodes[node.ID] = node
	g.order = append(g.order, node.ID)
	report.Components++
	return true
}

func (g *unifiedGraph) addEdge(from, to string, report *Report, path string) bool {
	if from == "" || to == "" {
		return false
	}
	if _, ok := g.nodes[from]; !ok {
		return false
	}
	if _, ok := g.nodes[to]; !ok {
		return false
	}
	if g.edges[from] == nil {
		g.edges[from] = make(map[string]bool)
	}
	g.edges[from][to] = true
	return true
}

func (g *unifiedGraph) root(id, path string, report *Report) {
	if id == "" || isSPDXSpecial(id) || isExternalSPDXRef(id) {
		return
	}
	if _, exists := g.roots[id]; exists {
		return
	}
	g.roots[id] = true
	g.rootPaths[id] = path
}

func hasCode(findings []Finding, code string) bool {
	for _, f := range findings {
		if f.Code == code {
			return true
		}
	}
	return false
}

func detectFormat(raw map[string]any, report *Report) (string, bool) {
	spdxVersion, _ := asString(raw["spdxVersion"])
	bomFormat, _ := asString(raw["bomFormat"])
	specVersion, _ := asString(raw["specVersion"])

	hasSPDX := spdxVersion != ""
	hasCDX := bomFormat != ""
	if hasSPDX && hasCDX {
		addFinding(report, CodeUnsupportedFormat, SeverityError, "",
			"", "document declares both SPDX and CycloneDX discriminators", "")
		return "", false
	}
	if hasSPDX {
		if spdxVersion != "SPDX-2.3" {
			addFinding(report, CodeUnsupportedSpecVersion, SeverityError, "/spdxVersion",
				"", fmt.Sprintf("unsupported SPDX version %q; expected SPDX-2.3", spdxVersion), spdxVersion)
			return "", false
		}
		return FormatSPDX, true
	}
	if hasCDX {
		if bomFormat != "CycloneDX" {
			addFinding(report, CodeUnsupportedFormat, SeverityError, "/bomFormat",
				"", fmt.Sprintf("unsupported BOM format %q", bomFormat), bomFormat)
			return "", false
		}
		if specVersion != "1.5" {
			addFinding(report, CodeUnsupportedSpecVersion, SeverityError, "/specVersion",
				"", fmt.Sprintf("unsupported CycloneDX version %q; expected 1.5", specVersion), specVersion)
			return "", false
		}
		return FormatCycloneDX, true
	}
	addFinding(report, CodeUnsupportedFormat, SeverityError, "",
		"", "document is neither SPDX 2.3 nor CycloneDX 1.5 JSON", "")
	return "", false
}

func inspectSPDX(raw map[string]any, ep effectivePolicy, report *Report) {
	g := newUnifiedGraph(ep.maxComponents)
	docID, _ := asString(raw["SPDXID"])
	if docID == "" {
		addFinding(report, CodeMalformedDocument, SeverityError, "/SPDXID",
			"", "SPDX document is missing SPDXID", "")
	} else {
		g.reserveID(docID, "/SPDXID", report)
	}

	parseSPDXElements(raw, "packages", "package", g, report)
	parseSPDXElements(raw, "files", "file", g, report)
	parseSPDXElements(raw, "snippets", "snippet", g, report)

	var declaredRoots []rootDeclaration
	declaredSet := make(map[string]bool)
	if values, ok := asArray(raw["documentDescribes"]); ok {
		for i, item := range values {
			id, ok := asString(item)
			path := fmt.Sprintf("/documentDescribes/%d", i)
			if !ok || id == "" {
				addFinding(report, CodeRootDeclarationInvalid, SeverityError, path,
					"", "documentDescribes entry must be a non-empty string", "")
				continue
			}
			if declaredSet[id] {
				addFinding(report, CodeRootDeclarationInvalid, SeverityError, path, id,
					"root component is declared more than once in documentDescribes", "")
				continue
			}
			declaredSet[id] = true
			declaredRoots = append(declaredRoots, rootDeclaration{ID: id, Path: path})
			g.root(id, path, report)
		}
	} else if _, exists := raw["documentDescribes"]; exists {
		addFinding(report, CodeMalformedDocument, SeverityError, "/documentDescribes",
			"", "documentDescribes must be an array", "")
	}

	type relationship struct {
		From string
		Type string
		To   string
		Path string
	}
	var relationships []relationship
	if values, ok := asArray(raw["relationships"]); ok {
		for i, item := range values {
			obj, ok := asObject(item)
			path := fmt.Sprintf("/relationships/%d", i)
			if !ok {
				addFinding(report, CodeMalformedDocument, SeverityError, path,
					"", "relationship must be an object", "")
				continue
			}
			from, fromOK := asString(obj["spdxElementId"])
			relType, typeOK := asString(obj["relationshipType"])
			to, toOK := asString(obj["relatedSpdxElement"])
			if !fromOK || !typeOK || !toOK || from == "" || relType == "" || to == "" {
				addFinding(report, CodeMalformedDocument, SeverityError, path,
					"", "relationship requires spdxElementId, relationshipType and relatedSpdxElement", "")
				continue
			}
			relationships = append(relationships, relationship{From: from, Type: strings.ToUpper(relType), To: to, Path: path})
		}
	} else if _, exists := raw["relationships"]; exists {
		addFinding(report, CodeMalformedDocument, SeverityError, "/relationships",
			"", "relationships must be an array", "")
	}

	describedByRel := make(map[string]string)
	for _, rel := range relationships {
		if rel.Type == "DESCRIBES" && rel.From == docID {
			describedByRel[rel.To] = rel.Path
			g.root(rel.To, rel.Path+"/relatedSpdxElement", report)
		}
		if rel.Type == "DESCRIBED_BY" && rel.To == docID {
			describedByRel[rel.From] = rel.Path
			g.root(rel.From, rel.Path+"/spdxElementId", report)
		}
	}

	for _, rel := range relationships {
		fromExists := g.nodeExistsOrExternal(rel.From)
		toExists := g.nodeExistsOrExternal(rel.To)
		if !fromExists {
			addFinding(report, CodeDanglingEdge, SeverityError, rel.Path+"/spdxElementId",
				rel.From, "relationship references an undeclared SPDX element", rel.From)
			continue
		}
		if !toExists {
			addFinding(report, CodeDanglingEdge, SeverityError, rel.Path+"/relatedSpdxElement",
				rel.To, "relationship references an undeclared SPDX element", rel.To)
			continue
		}
		if isExternalSPDXRef(rel.From) || isExternalSPDXRef(rel.To) ||
			isSPDXSpecial(rel.From) || isSPDXSpecial(rel.To) {
			continue
		}
		if _, fromIsNode := g.nodes[rel.From]; !fromIsNode {
			continue
		}
		if _, toIsNode := g.nodes[rel.To]; !toIsNode {
			// The document node is a declaration anchor, not a package node.
			continue
		}
		edgeFrom, edgeTo, meaningful := normalizedSPDXEdge(rel.Type, rel.From, rel.To)
		if meaningful {
			g.addEdge(edgeFrom, edgeTo, report, rel.Path)
		}
	}

	if len(declaredRoots) > 0 && len(describedByRel) > 0 {
		declaredMismatchSet := make(map[string]bool)
		for _, root := range declaredRoots {
			declaredMismatchSet[root.ID] = true
			if _, exists := describedByRel[root.ID]; !exists {
				addFinding(report, CodeRootDeclarationMismatch, SeverityError, root.Path,
					root.ID, "documentDescribes root has no matching DESCRIBES relationship", root.ID)
			}
		}
		for id, path := range describedByRel {
			if !declaredMismatchSet[id] {
				addFinding(report, CodeRootDeclarationMismatch, SeverityError, path,
					id, "DESCRIBES relationship root is absent from documentDescribes", id)
			}
		}
	}

	for id, path := range g.rootPaths {
		if _, exists := g.nodes[id]; !exists {
			addFinding(report, CodeRootDeclarationInvalid, SeverityError, path, id,
				"declared root component does not exist", id)
		}
	}

	validateGraph(g, report, ep)
}

type rootDeclaration struct {
	ID   string
	Path string
}

func parseSPDXElements(raw map[string]any, field, kind string, g *unifiedGraph, report *Report) {
	values, ok := asArray(raw[field])
	if !ok {
		if _, exists := raw[field]; exists {
			addFinding(report, CodeMalformedDocument, SeverityError, "/"+field,
				"", field+" must be an array", "")
		}
		return
	}
	for i, item := range values {
		obj, ok := asObject(item)
		path := fmt.Sprintf("/%s/%d", field, i)
		if !ok {
			addFinding(report, CodeMalformedDocument, SeverityError, path,
				"", "SPDX element must be an object", "")
			continue
		}
		id, _ := asString(obj["SPDXID"])
		descriptiveName, _ := asString(obj["name"])
		if descriptiveName == "" {
			descriptiveName, _ = asString(obj["packageName"])
		}
		node := &componentNode{
			ID: id, Name: descriptiveName, Path: path, Kind: kind,
			Version: stringField(obj, "versionInfo"), Group: stringField(obj, "supplier"),
		}

		if refs, ok := asArray(obj["externalRefs"]); ok {
			for j, refItem := range refs {
				ref, ok := asObject(refItem)
				refPath := fmt.Sprintf("%s/externalRefs/%d", path, j)
				if !ok {
					addFinding(report, CodeMalformedDocument, SeverityError, refPath,
						id, "externalRef must be an object", "")
					continue
				}
				refType, _ := asString(ref["referenceType"])
				locator, _ := asString(ref["referenceLocator"])
				if locator == "" {
					addFinding(report, CodeMalformedDocument, SeverityError, refPath+"/referenceLocator",
						id, "externalRef is missing referenceLocator", "")
					continue
				}
				switch strings.ToLower(refType) {
				case "purl":
					node.PURLs = append(node.PURLs, locator)
					node.PURLPaths = append(node.PURLPaths, refPath+"/referenceLocator")
				case "cpe23type", "cpe23":
					node.CPEs = append(node.CPEs, locator)
					node.CPEPaths = append(node.CPEPaths, refPath+"/referenceLocator")
				}
			}
		} else if _, exists := obj["externalRefs"]; exists {
			addFinding(report, CodeMalformedDocument, SeverityError, path+"/externalRefs",
				id, "externalRefs must be an array", "")
		}
		if checksums, ok := asArray(obj["checksums"]); ok {
			for j, checkItem := range checksums {
				check, ok := asObject(checkItem)
				checkPath := fmt.Sprintf("%s/checksums/%d", path, j)
				if !ok {
					addFinding(report, CodeHashMalformed, SeverityError, checkPath,
						id, "checksum must be an object", "")
					continue
				}
				algorithm, _ := asString(check["algorithm"])
				value, _ := asString(check["checksumValue"])
				node.Checksums = append(node.Checksums, checksumValue{
					Algorithm: algorithm, Value: value, Path: checkPath,
				})
			}
		} else if _, exists := obj["checksums"]; exists {
			addFinding(report, CodeHashMalformed, SeverityError, path+"/checksums",
				id, "checksums must be an array", "")
		}
		addLicenseField(node, obj, "licenseConcluded", path, id, report)
		addLicenseField(node, obj, "licenseDeclared", path, id, report)

		g.addNode(node, report)
	}
}

func addLicenseField(node *componentNode, obj map[string]any, field, path, id string, report *Report) {
	value, ok := asString(obj[field])
	if !ok {
		if _, exists := obj[field]; exists {
			addFinding(report, CodeMalformedDocument, SeverityError, path+"/"+field,
				id, field+" must be a string", "")
		}
		return
	}
	if value == "" || value == "NONE" || value == "NOASSERTION" {
		return
	}
	node.Licenses = append(node.Licenses, licenseValue{
		Value: value, Path: path + "/" + field, Kind: "spdx-expression",
	})
}

func (g *unifiedGraph) nodeExistsOrExternal(id string) bool {
	if isSPDXSpecial(id) || isExternalSPDXRef(id) {
		return true
	}
	if id == "" {
		return false
	}
	if _, exists := g.nodes[id]; exists {
		return true
	}
	_, reserved := g.ids[id]
	return reserved
}

func normalizedSPDXEdge(relType, from, to string) (string, string, bool) {
	switch relType {
	case "DEPENDS_ON", "CONTAINS", "ANCESTOR_OF", "CONTAINS_PACKAGE":
		return from, to, true
	case "DEPENDENCY_OF", "CONTAINED_BY", "DESCENDANT_OF":
		return to, from, true
	case "DESCRIBES", "DESCRIBED_BY":
		return "", "", false
	}
	if strings.HasSuffix(relType, "_OF") && strings.Contains(relType, "DEPENDENCY") {
		return to, from, true
	}
	return "", "", false
}

func isSPDXSpecial(id string) bool {
	return id == "NONE" || id == "NOASSERTION"
}

func isExternalSPDXRef(id string) bool {
	return strings.HasPrefix(id, "DocumentRef-") && strings.Contains(id, ":")
}

func inspectCycloneDX(raw map[string]any, ep effectivePolicy, report *Report) {
	g := newUnifiedGraph(ep.maxComponents)
	var rootID string

	if metadata, ok := asObject(raw["metadata"]); ok {
		if component, ok := asObject(metadata["component"]); ok {
			node := parseCycloneDXComponent(component, "/metadata/component", g, report)
			if node != nil {
				rootID = node.ID
			}
			parseNestedComponents(component, "/metadata/component", g, report)
		}
	} else if _, exists := raw["metadata"]; exists {
		addFinding(report, CodeMalformedDocument, SeverityError, "/metadata",
			"", "metadata must be an object", "")
	}

	if components, ok := asArray(raw["components"]); ok {
		parseCycloneDXComponents(components, "/components", g, report)
	} else if _, exists := raw["components"]; exists {
		addFinding(report, CodeMalformedDocument, SeverityError, "/components",
			"", "components must be an array", "")
	}
	if services, ok := asArray(raw["services"]); ok {
		parseCycloneDXServices(services, "/services", g, report)
	}

	if rootID != "" {
		g.root(rootID, "/metadata/component/bom-ref", report)
	} else if report.Components > 0 {
		addFinding(report, CodeRootMissing, SeverityWarning, "/metadata/component",
			"", "CycloneDX metadata.component has no bom-ref; orphan reachability is indeterminate", "")
	}

	if dependencies, ok := asArray(raw["dependencies"]); ok {
		for i, item := range dependencies {
			obj, ok := asObject(item)
			path := fmt.Sprintf("/dependencies/%d", i)
			if !ok {
				addFinding(report, CodeMalformedDocument, SeverityError, path,
					"", "dependency entry must be an object", "")
				continue
			}
			ref, refOK := asString(obj["ref"])
			if !refOK || ref == "" {
				addFinding(report, CodeMalformedDocument, SeverityError, path+"/ref",
					"", "dependency entry requires a non-empty ref", "")
				continue
			}
			if _, exists := g.nodes[ref]; !exists {
				addFinding(report, CodeDanglingEdge, SeverityError, path+"/ref",
					ref, "dependency ref points to an undeclared bom-ref", ref)
			}
			dependsOn, ok := asArray(obj["dependsOn"])
			if !ok {
				if _, exists := obj["dependsOn"]; exists {
					addFinding(report, CodeMalformedDocument, SeverityError, path+"/dependsOn",
						ref, "dependsOn must be an array", "")
				}
				continue
			}
			for j, targetItem := range dependsOn {
				target, ok := asString(targetItem)
				targetPath := fmt.Sprintf("%s/dependsOn/%d", path, j)
				if !ok || target == "" {
					addFinding(report, CodeMalformedDocument, SeverityError, targetPath,
						ref, "dependsOn target must be a non-empty string", "")
					continue
				}
				if _, exists := g.nodes[target]; !exists {
					addFinding(report, CodeDanglingEdge, SeverityError, targetPath,
						target, "dependsOn target is not a declared bom-ref", target)
					continue
				}
				g.addEdge(ref, target, report, targetPath)
			}
		}
	} else if _, exists := raw["dependencies"]; exists {
		addFinding(report, CodeMalformedDocument, SeverityError, "/dependencies",
			"", "dependencies must be an array", "")
	}

	validateGraph(g, report, ep)
}

func parseCycloneDXComponents(values []any, basePath string, g *unifiedGraph, report *Report) {
	for i, item := range values {
		path := fmt.Sprintf("%s/%d", basePath, i)
		obj, ok := asObject(item)
		if !ok {
			addFinding(report, CodeMalformedDocument, SeverityError, path,
				"", "component must be an object", "")
			continue
		}
		parseCycloneDXComponent(obj, path, g, report)
		parseNestedComponents(obj, path, g, report)
	}
}

func parseNestedComponents(obj map[string]any, basePath string, g *unifiedGraph, report *Report) {
	if nested, ok := asArray(obj["components"]); ok {
		parseCycloneDXComponents(nested, basePath+"/components", g, report)
	}
}

func parseCycloneDXComponent(obj map[string]any, path string, g *unifiedGraph, report *Report) *componentNode {
	id, _ := asString(obj["bom-ref"])
	node := &componentNode{
		ID: id, Name: stringField(obj, "name"), Version: stringField(obj, "version"),
		Group: stringField(obj, "group"), Path: path, Kind: "component",
	}
	if purlRaw, exists := obj["purl"]; exists {
		purl, ok := asString(purlRaw)
		if !ok {
			addFinding(report, CodeMalformedDocument, SeverityError, path+"/purl",
				id, "purl must be a string", "")
		} else if purl != "" {
			node.PURLs = []string{purl}
			node.PURLPaths = []string{path + "/purl"}
		}
	}
	if cpeRaw, exists := obj["cpe"]; exists {
		cpe, ok := asString(cpeRaw)
		if !ok {
			addFinding(report, CodeMalformedDocument, SeverityError, path+"/cpe",
				id, "cpe must be a string", "")
		} else if cpe != "" {
			node.CPEs = []string{cpe}
			node.CPEPaths = []string{path + "/cpe"}
		}
	}
	if checksums, ok := asArray(obj["hashes"]); ok {
		for i, item := range checksums {
			check, ok := asObject(item)
			checkPath := fmt.Sprintf("%s/hashes/%d", path, i)
			if !ok {
				addFinding(report, CodeHashMalformed, SeverityError, checkPath,
					id, "hash must be an object", "")
				continue
			}
			node.Checksums = append(node.Checksums, checksumValue{
				Algorithm: stringField(check, "alg"), Value: stringField(check, "content"), Path: checkPath,
			})
		}
	} else if _, exists := obj["hashes"]; exists {
		addFinding(report, CodeHashMalformed, SeverityError, path+"/hashes",
			id, "hashes must be an array", "")
	}
	if licenses, ok := asArray(obj["licenses"]); ok {
		for i, item := range licenses {
			licensePath := fmt.Sprintf("%s/licenses/%d", path, i)
			switch value := item.(type) {
			case string:
				node.Licenses = append(node.Licenses, licenseValue{
					Value: value, Path: licensePath, Kind: "spdx-expression",
				})
			case map[string]any:
				if expression, ok := asString(value["expression"]); ok && expression != "" {
					node.Licenses = append(node.Licenses, licenseValue{
						Value: expression, Path: licensePath + "/expression", Kind: "spdx-expression",
					})
				} else if license, ok := asObject(value["license"]); ok {
					if licenseID, ok := asString(license["id"]); ok && licenseID != "" {
						node.Licenses = append(node.Licenses, licenseValue{
							Value: licenseID, Path: licensePath + "/license/id", Kind: "spdx-id",
						})
					} else if licenseName, ok := asString(license["name"]); ok && licenseName != "" {
						node.Licenses = append(node.Licenses, licenseValue{
							Value: licenseName, Path: licensePath + "/license/name", Kind: "license-name",
						})
					} else {
						addFinding(report, CodeMalformedDocument, SeverityError, licensePath+"/license",
							id, "license object requires a non-empty id or name", "")
					}
				} else {
					addFinding(report, CodeMalformedDocument, SeverityError, licensePath,
						id, "license entry requires an expression or license object", "")
				}
			default:
				addFinding(report, CodeMalformedDocument, SeverityError, licensePath,
					id, "license entry must be a string or object", "")
			}
		}
	} else if _, exists := obj["licenses"]; exists {
		addFinding(report, CodeMalformedDocument, SeverityError, path+"/licenses",
			id, "licenses must be an array", "")
	}
	added := g.addNode(node, report)
	if added {
		return node
	}
	if existing, ok := g.nodes[id]; ok {
		return existing
	}
	return node
}

func parseCycloneDXServices(values []any, basePath string, g *unifiedGraph, report *Report) {
	for i, item := range values {
		path := fmt.Sprintf("%s/%d", basePath, i)
		obj, ok := asObject(item)
		if !ok {
			continue
		}
		id, _ := asString(obj["bom-ref"])
		if id != "" {
			g.addNode(&componentNode{
				ID: id, Name: stringField(obj, "name"), Version: stringField(obj, "version"),
				Path: path, Kind: "service",
			}, report)
		}
		if nested, ok := asArray(obj["services"]); ok {
			parseCycloneDXServices(nested, path+"/services", g, report)
		}
	}
}

func validateGraph(g *unifiedGraph, report *Report, ep effectivePolicy) {
	report.Roots = report.Roots[:0]
	for id := range g.roots {
		report.Roots = append(report.Roots, id)
	}
	if len(g.roots) == 0 && len(g.nodes) > 0 {
		addFinding(report, CodeRootMissing, SeverityError, "",
			"", "no root component is declared; orphan reachability was not evaluated", "")
	}
	if len(g.roots) > 0 {
		reachable := g.reachableFromRoots()
		for _, id := range g.order {
			node := g.nodes[id]
			if node.Kind != "package" && node.Kind != "component" {
				continue
			}
			if g.roots[id] {
				continue
			}
			if !reachable[id] {
				addFinding(report, CodeOrphanComponent, SeverityError, node.Path, id,
					"component is unreachable from any declared root", id)
			}
		}
	}
	for _, cycle := range g.findCycles() {
		path := strings.Join(cycle, " -> ")
		addFinding(report, CodeDependencyCycle, SeverityError, "",
			cycle[0], "dependency graph contains a directed cycle", path)
	}

	report.Edges = 0
	for _, targets := range g.edges {
		report.Edges += len(targets)
	}
	report.Components = len(g.nodes)
	for _, node := range g.nodes {
		validateNodeSecurity(node, ep, report)
	}
}

func stringField(obj map[string]any, field string) string {
	value, _ := asString(obj[field])
	return value
}

func asObject(value any) (map[string]any, bool) {
	obj, ok := value.(map[string]any)
	return obj, ok
}

func asArray(value any) ([]any, bool) {
	values, ok := value.([]any)
	return values, ok
}

func asString(value any) (string, bool) {
	text, ok := value.(string)
	return text, ok
}
