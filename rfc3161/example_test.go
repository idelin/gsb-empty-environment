package rfc3161_test

import (
	"crypto/x509"
	"encoding/asn1"
	"fmt"
	"math/big"

	"formal.local/w29-71d2312c21/rfc3161"
)

// This example shows the caller-facing API shape. It cannot construct a real
// token without a PKI, so it only demonstrates option wiring.
func ExampleVerifyTimeStampResponse() {
	var rawToken []byte // ASN.1 DER TimeStampResp returned by the TSA
	var tsaRoot *x509.Certificate

	roots := x509.NewCertPool()
	roots.AddCert(tsaRoot)

	opts := rfc3161.Options{
		TrustedRoots:       roots,
		AllowedPolicies:    []asn1.ObjectIdentifier{{1, 2, 3, 4, 5}},
		Data:               []byte("archived document bytes"),
		ExpectedNonce:      big.NewInt(424242),
		MaxAccuracySeconds: 30,
	}
	ts, err := rfc3161.VerifyTimeStampResponse(rawToken, opts)
	if err != nil {
		fmt.Println("token rejected:", err)
		return
	}
	fmt.Println("timestamp verified at", ts.GenTime.UTC())
}
