#pragma once

#include "scep/models.hpp"

namespace scep {

// Parses a full Name SEQUENCE TLV (tag 0x30).
DistinguishedName parseNameTlv(ByteView nameTlv);

// Parses an AlgorithmIdentifier SEQUENCE TLV and returns its OID.
std::string parseAlgorithmIdentifierOid(ByteView algIdTlv);

// Iterates an Extensions SEQUENCE TLV; returns the extnValue OCTET STRING
// payload for the first extension with `extensionOid`, or false.
bool extractExtensionValue(ByteView extensionsTlv, const std::string& extensionOid,
                           Bytes& extnValueContent);

// Parses a SubjectAltName extension value (GeneralNames DER).
SubjectAltName parseSanGeneralNames(ByteView generalNamesTlv);

// Parses the SAN extension out of an Extensions SEQUENCE TLV.
SubjectAltName parseSanFromExtensions(ByteView extensionsTlv);

// Reads one Attribute SEQUENCE TLV from a reader positioned at its start.
// Returns false on structural failure; on success fills oid and the value
// TLVs found inside attrValues SET.
struct ParsedAttribute {
  std::string oid;
  std::vector<DerTlv> values;
};
bool parseAttributeTlv(const DerTlv& attributeTlv, ParsedAttribute& out);

}  // namespace scep
