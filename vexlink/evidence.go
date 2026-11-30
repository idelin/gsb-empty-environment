package vexlink

import "fmt"

// verifiedBundle is the signature-checked, typed view of Evidence. Any
// unsigned, tampered or untrusted material is recorded in Gaps so the caller
// must produce an unknown verdict rather than silently ignoring it.
type verifiedBundle struct {
	link       LinkManifest
	configs    map[string]*CandidateConfig
	summaries  map[string]*ObjectSummary
	archives   map[string]*ArchiveManifest
	summaryEnv map[string]Envelope
	gaps       []string
}

// LoadEvidence verifies every signature needed by the acceptance decision and
// returns the decoded, cross-checked material together with explicit evidence
// gaps. It never executes a binary; it only parses signed declarations.
func LoadEvidence(in *Evidence) (*verifiedBundle, error) {
	if in == nil {
		return nil, fmt.Errorf("nil evidence")
	}
	b := &verifiedBundle{
		configs:    map[string]*CandidateConfig{},
		summaries:  map[string]*ObjectSummary{},
		archives:   map[string]*ArchiveManifest{},
		summaryEnv: map[string]Envelope{},
	}

	if err := VerifyEnvelope(in.Link, in.Trust.HostKeys, &b.link); err != nil {
		return nil, fmt.Errorf("link manifest: %w", err)
	}
	if in.Link.ContentType != TypeLinkManifest {
		return nil, fmt.Errorf("link manifest has content type %q", in.Link.ContentType)
	}

	for digestHex, env := range in.Configs {
		var cfg CandidateConfig
		if err := VerifyEnvelope(env, in.Trust.HostKeys, &cfg); err != nil {
			b.gaps = append(b.gaps, fmt.Sprintf("config %s: %v", digestHex, err))
			continue
		}
		if env.ContentType != TypeCandidateConfig {
			b.gaps = append(b.gaps, fmt.Sprintf("config %s: wrong content type", digestHex))
			continue
		}
		if hexKey(cfg.Digest) != digestHex {
			b.gaps = append(b.gaps, fmt.Sprintf("config %s: digest key mismatch", digestHex))
			continue
		}
		b.configs[digestHex] = &cfg
	}

	for memberHex, env := range in.Summaries {
		var summary ObjectSummary
		if err := VerifyEnvelope(env, in.Trust.CompilerVEXKeys, &summary); err != nil {
			b.gaps = append(b.gaps, fmt.Sprintf("summary %s: %v", memberHex, err))
			continue
		}
		if env.ContentType != TypeObjectSummary {
			b.gaps = append(b.gaps, fmt.Sprintf("summary %s: wrong content type", memberHex))
			continue
		}
		b.summaries[memberHex] = &summary
		b.summaryEnv[memberHex] = env
	}

	for archiveID, env := range in.Archives {
		var manifest ArchiveManifest
		if err := VerifyEnvelope(env, in.Trust.ArchiverKeys, &manifest); err != nil {
			b.gaps = append(b.gaps, fmt.Sprintf("archive %s: %v", archiveID, err))
			continue
		}
		if env.ContentType != TypeArchiveManifest {
			b.gaps = append(b.gaps, fmt.Sprintf("archive %s: wrong content type", archiveID))
			continue
		}
		if manifest.ArchiveID != archiveID {
			b.gaps = append(b.gaps, fmt.Sprintf("archive %s: id mismatch", archiveID))
			continue
		}
		b.archives[archiveID] = &manifest
	}

	return b, nil
}
