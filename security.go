package sbomguard

func validateNodeSecurity(node *componentNode, policy effectivePolicy, report *Report) {
	type parsedPURL struct {
		Raw   string
		Path  string
		Parts purlParts
	}
	type parsedCPE struct {
		Parts cpeParts
	}
	var validPURLs []parsedPURL
	var validCPEs []parsedCPE

	for i, raw := range node.PURLs {
		path := node.Path + "/purl"
		if i < len(node.PURLPaths) && node.PURLPaths[i] != "" {
			path = node.PURLPaths[i]
		}
		parts, ok := validatePURL(raw, path, node.ID, policy, report)
		if ok {
			validPURLs = append(validPURLs, parsedPURL{Raw: raw, Path: path, Parts: parts})
		}
	}
	for i, raw := range node.CPEs {
		path := node.Path + "/cpe"
		if i < len(node.CPEPaths) && node.CPEPaths[i] != "" {
			path = node.CPEPaths[i]
		}
		parts, ok := validateCPE(raw, path, node.ID, policy, report)
		if ok {
			validCPEs = append(validCPEs, parsedCPE{Parts: parts})
		}
	}
	for _, check := range node.Checksums {
		validateChecksum(check, node.ID, policy, report)
	}
	for _, license := range node.Licenses {
		if license.Value == "NONE" || license.Value == "NOASSERTION" {
			continue
		}
		if license.Kind == "license-name" {
			if len(policy.licenses) > 0 && !policy.licenses[license.Value] {
				addFinding(report, CodeLicenseDenied, SeverityError, license.Path, node.ID,
					"non-SPDX license name is not allowed by policy", license.Value)
			}
			continue
		}
		validateLicenseExpression(license.Value, license.Path, node.ID, policy, report)
	}
	for _, purl := range validPURLs {
		for _, cpe := range validCPEs {
			checkPURLCPEConflict(node.ID, purl.Path, purl.Parts, purl.Raw, cpe.Parts, report)
		}
	}
}
