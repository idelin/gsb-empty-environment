package rpki

import (
	"crypto/sha256"
	"math/big"
	"time"
)

type manifestBuildOptions struct {
	number       *big.Int
	thisUpdate   time.Time
	nextUpdate   time.Time
	files        []FileAndHash
	rawNames     map[string][]byte // file name -> raw TLV override (negative tests)
	rawHash      map[string][]byte // file name -> raw BIT STRING override
	hashAlg      []byte            // override fileHashAlg node (full TLV)
	versionBytes []byte            // override version field TLV
}

func buildManifestEContent(opts manifestBuildOptions) []byte {
	if opts.number == nil {
		opts.number = big.NewInt(1)
	}
	if opts.thisUpdate.IsZero() {
		opts.thisUpdate = time.Date(2026, 11, 30, 10, 0, 0, 0, time.UTC)
	}
	if opts.nextUpdate.IsZero() {
		opts.nextUpdate = opts.thisUpdate.Add(24 * time.Hour)
	}

	versionField := derContext(0, false, derInt64(0)[2:])
	if opts.versionBytes != nil {
		versionField = opts.versionBytes
	}

	var entries []byte
	for _, file := range opts.files {
		nameTLV := derIA5String(file.Name)
		if raw, ok := opts.rawNames[file.Name]; ok {
			nameTLV = raw
		}
		hashTLV := derBitString(file.Hash)
		if raw, ok := opts.rawHash[file.Name]; ok {
			hashTLV = raw
		}
		entries = derConcat(entries, derSequence(nameTLV, hashTLV))
	}

	hashAlg := derSequence(derOID(oidSHA256))
	if opts.hashAlg != nil {
		hashAlg = opts.hashAlg
	}

	return derSequence(
		versionField,
		derInteger(opts.number),
		derGeneralizedTime(opts.thisUpdate.Format("20060102150405Z")),
		derGeneralizedTime(opts.nextUpdate.Format("20060102150405Z")),
		hashAlg,
		derContext(1, true, entries),
	)
}

func sha256Of(data []byte) []byte {
	sum := sha256.Sum256(data)
	return sum[:]
}

func sampleFiles() (map[string][]byte, []FileAndHash) {
	repo := map[string][]byte{
		"abc.cer": []byte("certificate-data"),
		"abc.crl": []byte("crl-data"),
		"roa.roa": []byte("roa-object"),
	}
	list := make([]FileAndHash, 0, len(repo))
	for name, data := range repo {
		list = append(list, FileAndHash{Name: name, Hash: sha256Of(data)})
	}
	return repo, list
}
