#include "pdfsec_internal.hpp"

#include <algorithm>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace pdfsec::detail {

namespace {

struct RoleModel {
  int root_number = -1;

  std::set<int> reachable;          // full object graph closure from /Root
  std::set<int> pages_tree;         // /Pages nodes (root and intermediates)
  std::set<int> page_numbers;       // /Page leaf objects
  std::set<int> content_numbers;    // page /Contents stream objects
  std::set<int> annot_numbers;      // objects in page /Annots lists
  std::set<int> annot_carriers;     // indirect arrays backing /Annots
  std::set<int> font_numbers;       // font dictionary objects
  std::set<int> xobject_numbers;    // /XObject objects (forms/images)
  std::set<int> acroform_numbers;   // /AcroForm dictionary objects
  std::set<int> field_numbers;      // AcroForm field objects
  std::set<int> field_carriers;     // indirect arrays backing /Fields
};

void collect_refs(const PdfValue& value, std::set<int>& refs);

void collect_refs_in_dict(const PdfDict& dict, std::set<int>& refs) {
  for (const PdfDictEntry& entry : dict.entries) collect_refs(entry.value, refs);
}

void collect_refs(const PdfValue& value, std::set<int>& refs) {
  switch (value.type) {
    case ValueType::Ref:
      refs.insert(value.ref.number);
      break;
    case ValueType::Array:
      if (value.array) {
        for (const PdfValue& item : value.array->items) collect_refs(item, refs);
      }
      break;
    case ValueType::Dict:
      if (value.dict) collect_refs_in_dict(*value.dict, refs);
      break;
    default:
      break;
  }
}

const PdfDict* dict_of_record(const ObjectRecord* record) {
  if (record != nullptr && record->has_dict && record->dict) {
    return record->dict.get();
  }
  return nullptr;
}

// Walk a /Resources dictionary (inline or indirect), classifying fonts and
// XObjects and recursively descending into form XObject resources.
void inspect_resources(const ParsedPdf& pdf, const PdfDict& resources,
                       int boundary, RoleModel& roles, int depth) {
  if (depth > 8) return;

  if (const PdfValue* fonts = resources.find("Font")) {
    const PdfDict* font_dict = nullptr;
    std::shared_ptr<PdfDict> owned;
    if (fonts->type == ValueType::Dict && fonts->dict) {
      font_dict = fonts->dict.get();
    } else if (fonts->type == ValueType::Ref) {
      const ObjectRecord* record = resolve_ref_at(pdf, fonts->ref, boundary);
      font_dict = dict_of_record(record);
    }
    if (font_dict != nullptr) {
      for (const PdfDictEntry& entry : font_dict->entries) {
        if (entry.value.type == ValueType::Ref) {
          roles.font_numbers.insert(entry.value.ref.number);
        }
      }
    }
  }

  if (const PdfValue* xobjects = resources.find("XObject")) {
    const PdfDict* xobj_dict = nullptr;
    if (xobjects->type == ValueType::Dict && xobjects->dict) {
      xobj_dict = xobjects->dict.get();
    } else if (xobjects->type == ValueType::Ref) {
      const ObjectRecord* record = resolve_ref_at(pdf, xobjects->ref, boundary);
      xobj_dict = dict_of_record(record);
    }
    if (xobj_dict != nullptr) {
      for (const PdfDictEntry& entry : xobj_dict->entries) {
        if (entry.value.type != ValueType::Ref) continue;
        const int xobj_number = entry.value.ref.number;
        roles.xobject_numbers.insert(xobj_number);
        const ObjectRecord* xobj_record =
            latest_object_at(pdf, xobj_number, boundary);
        const PdfDict* xobj_dict_local = dict_of_record(xobj_record);
        if (xobj_dict_local == nullptr) continue;
        const std::string* subtype = xobj_dict_local->name_of("Subtype");
        if (subtype == nullptr || *subtype != "Form") continue;
        if (const PdfValue* nested = xobj_dict_local->find("Resources")) {
          if (nested->type == ValueType::Dict && nested->dict) {
            inspect_resources(pdf, *nested->dict, boundary, roles, depth + 1);
          } else if (nested->type == ValueType::Ref) {
            const ObjectRecord* nested_record =
                resolve_ref_at(pdf, nested->ref, boundary);
            if (const PdfDict* nested_dict = dict_of_record(nested_record)) {
              inspect_resources(pdf, *nested_dict, boundary, roles, depth + 1);
            }
          }
        }
      }
    }
  }
}

void inspect_page(const ParsedPdf& pdf, const PdfDict& page_dict,
                  int boundary, RoleModel& roles) {
  if (const PdfValue* contents = page_dict.find("Contents")) {
    if (contents->type == ValueType::Ref) {
      roles.content_numbers.insert(contents->ref.number);
    } else {
      for (int number : ref_list_at(pdf, *contents, boundary)) {
        roles.content_numbers.insert(number);
      }
    }
  }
  if (const PdfValue* annots = page_dict.find("Annots")) {
    if (annots->type == ValueType::Ref) {
      roles.annot_carriers.insert(annots->ref.number);
    }
    for (int number : ref_list_at(pdf, *annots, boundary)) {
      roles.annot_numbers.insert(number);
    }
  }
  if (const PdfValue* resources = page_dict.find("Resources")) {
    if (resources->type == ValueType::Dict && resources->dict) {
      inspect_resources(pdf, *resources->dict, boundary, roles, 0);
    } else if (resources->type == ValueType::Ref) {
      const ObjectRecord* record =
          resolve_ref_at(pdf, resources->ref, boundary);
      if (const PdfDict* dict = dict_of_record(record)) {
        inspect_resources(pdf, *dict, boundary, roles, 0);
      }
    }
  }
}

void walk_pages_tree(const ParsedPdf& pdf, int number, int boundary,
                     RoleModel& roles, int depth) {
  if (depth > 64 || roles.pages_tree.count(number) != 0) return;
  const ObjectRecord* record = latest_object_at(pdf, number, boundary);
  const PdfDict* dict = dict_of_record(record);
  if (dict == nullptr) return;
  roles.pages_tree.insert(number);

  const std::string* type = dict->name_of("Type");
  if (type != nullptr && *type == "Page") {
    roles.page_numbers.insert(number);
    inspect_page(pdf, *dict, boundary, roles);
    return;
  }
  const PdfValue* kids = dict->find("Kids");
  if (kids != nullptr) {
    for (int kid : ref_list_at(pdf, *kids, boundary)) {
      walk_pages_tree(pdf, kid, boundary, roles, depth + 1);
    }
  }
}

void walk_field_tree(const ParsedPdf& pdf, int number, int boundary,
                     RoleModel& roles, int depth) {
  if (depth > 64 || roles.field_numbers.count(number) != 0) return;
  const ObjectRecord* record = latest_object_at(pdf, number, boundary);
  const PdfDict* dict = dict_of_record(record);
  if (dict == nullptr) return;
  roles.field_numbers.insert(number);
  if (const PdfValue* kids = dict->find("Kids")) {
    for (int kid : ref_list_at(pdf, *kids, boundary)) {
      walk_field_tree(pdf, kid, boundary, roles, depth + 1);
    }
  }
}

RoleModel build_role_model(const ParsedPdf& pdf, int boundary) {
  RoleModel roles;
  if (boundary < 0 ||
      boundary >= static_cast<int>(pdf.revisions.size())) {
    return roles;
  }
  const Revision& revision =
      pdf.revisions[static_cast<std::size_t>(boundary)];
  if (!revision.has_root) return roles;
  roles.root_number = revision.root_value.ref.number;

  // Full reachable closure from the Catalog.
  std::vector<int> stack{roles.root_number};
  while (!stack.empty()) {
    const int number = stack.back();
    stack.pop_back();
    if (roles.reachable.count(number) != 0) continue;
    const ObjectRecord* record = latest_object_at(pdf, number, boundary);
    if (record == nullptr) continue;
    roles.reachable.insert(number);
    std::set<int> refs;
    collect_refs(record->value, refs);
    for (int ref : refs) {
      if (roles.reachable.count(ref) == 0) stack.push_back(ref);
    }
  }

  const ObjectRecord* root_record =
      latest_object_at(pdf, roles.root_number, boundary);
  const PdfDict* root_dict = dict_of_record(root_record);
  if (root_dict == nullptr) return roles;

  if (const PdfValue* pages = root_dict->find("Pages")) {
    if (pages->type == ValueType::Ref) {
      walk_pages_tree(pdf, pages->ref.number, boundary, roles, 0);
    }
  }

  if (const PdfValue* acroform = root_dict->find("AcroForm")) {
    const PdfDict* af_dict = nullptr;
    if (acroform->type == ValueType::Ref) {
      roles.acroform_numbers.insert(acroform->ref.number);
      const ObjectRecord* af_record =
          resolve_ref_at(pdf, acroform->ref, boundary);
      af_dict = dict_of_record(af_record);
    } else if (acroform->type == ValueType::Dict && acroform->dict) {
      af_dict = acroform->dict.get();
    }
    if (af_dict != nullptr) {
      if (const PdfValue* fields = af_dict->find("Fields")) {
        if (fields->type == ValueType::Ref) {
          roles.field_carriers.insert(fields->ref.number);
        }
        for (int field : ref_list_at(pdf, *fields, boundary)) {
          walk_field_tree(pdf, field, boundary, roles, 0);
        }
      }
    }
  }
  return roles;
}

// Deduplicating finding sink so the same attack found while auditing several
// signature revisions is reported exactly once.
class FindingSink {
public:
  void emit(Report& report, FindingCode code, Severity severity,
            std::string message, std::size_t offset, int object_number,
            int revision) {
    std::ostringstream key;
    key << static_cast<int>(code) << '|' << object_number << '|' << revision
        << '|' << offset;
    if (!keys_.insert(key.str()).second) return;
    add_finding(report, code, severity, std::move(message), offset,
                object_number, revision);
  }

private:
  std::set<std::string> keys_;
};

std::vector<int> array_object_numbers(const PdfValue& value) {
  std::vector<int> result;
  if (value.type == ValueType::Array && value.array) {
    for (const PdfValue& item : value.array->items) {
      if (item.type == ValueType::Ref) result.push_back(item.ref.number);
    }
  }
  return result;
}

// Require old_list to be a prefix of new_list; every appended reference must
// be a brand-new, geometrically valid signature field introduced after k.
bool check_append_only(const std::vector<int>& old_list,
                       const std::vector<int>& new_list,
                       const std::function<bool(int)>& legal_new_field,
                       FindingSink& sink, Report& report,
                       FindingCode violation_code, int owner_object,
                       int revision, const std::string& list_name) {
  bool ok = true;
  if (new_list.size() < old_list.size()) {
    sink.emit(report, violation_code, Severity::Critical,
              "incremental update shrinks /" + list_name + " of object " +
                  std::to_string(owner_object) + " after signature revision " +
                  std::to_string(revision),
              0, owner_object, revision);
    return false;
  }
  for (std::size_t i = 0; i < old_list.size(); ++i) {
    if (new_list[i] != old_list[i]) {
      sink.emit(report, violation_code, Severity::Critical,
                "incremental update reorders/replaces existing /" +
                    list_name +
                    " entry (old object " + std::to_string(old_list[i]) +
                    ", new object " + std::to_string(new_list[i]) + ") in " +
                    "object " + std::to_string(owner_object),
                0, owner_object, revision);
      ok = false;
    }
  }
  for (std::size_t i = old_list.size(); i < new_list.size(); ++i) {
    const int appended = new_list[i];
    if (!legal_new_field(appended)) {
      sink.emit(report, violation_code, Severity::Critical,
                "illegal addition to /" + list_name + " of object " +
                    std::to_string(owner_object) + ": appended object " +
                    std::to_string(appended) +
                    " is not an independent, ByteRange-valid later signature "
                    "field (shadow/Hide attack)",
                0, appended, revision);
      ok = false;
    }
  }
  return ok;
}

void audit_snapshot(const ParsedPdf& pdf,
                    const std::vector<SignatureRecord>& signatures, int k,
                    const std::set<int>& allowed_new_objects,
                    FindingSink& sink, Report& report) {
  const int last_segment =
      static_cast<int>(pdf.revisions.size()) - 1;
  const RoleModel roles = build_role_model(pdf, k);
  if (roles.root_number < 0) return;  // revision layer already reported this

  auto is_legal_new_signature_field = [&](int field_number) -> bool {
    const ObjectRecord* field_record =
        latest_object_at(pdf, field_number, last_segment);
    const PdfDict* field_dict = dict_of_record(field_record);
    if (field_dict == nullptr) return false;
    const std::string* ft = field_dict->name_of("FT");
    if (ft == nullptr || *ft != "Sig") return false;
    const PdfRef* v = field_dict->ref_of("V");
    if (v == nullptr) return false;
    for (const SignatureRecord& signature : signatures) {
      if (signature.signature_object != v->number ||
          !signature.geometry_valid || signature.revision <= k) {
        continue;
      }
      // The signature dictionary itself must be a genuine new object first
      // defined in its own revision (a rewrite of an old signed dictionary
      // is a protected-object overwrite, not a new signature).
      int earliest_segment = signature.revision;
      for (const ObjectRecord& candidate : pdf.objects) {
        if (candidate.number == signature.signature_object &&
            candidate.segment >= 0 && candidate.segment < earliest_segment) {
          earliest_segment = candidate.segment;
        }
      }
      if (earliest_segment == signature.revision) return true;
    }
    return false;
  };

  for (int r = k + 1; r <= last_segment; ++r) {
    for (const ObjectRecord& record : pdf.objects) {
      if (record.segment != r) continue;
      const int number = record.number;
      const ObjectRecord* old_record = latest_object_at(pdf, number, k);

      if (old_record == nullptr) {
        // Brand-new object in a post-signature revision.
        if (record.xref_stream) continue;  // revision cross-reference machinery
        if (allowed_new_objects.count(number) != 0) continue;
        std::string type_hint;
        if (record.dict) {
          if (const std::string* type = record.dict->name_of("Type")) {
            type_hint = " (/Type /" + *type + ")";
          } else if (const std::string* subtype =
                         record.dict->name_of("Subtype")) {
            type_hint = " (/Subtype /" + *subtype + ")";
          }
        }
        sink.emit(report, FindingCode::ShadowUnexpectedObjectAddition,
                  Severity::Critical,
                  "unexpected new object " + std::to_string(number) +
                      type_hint + " in incremental revision " +
                      std::to_string(r) +
                      "; only new independent signature fields, DSS and "
                      "timestamp structures are whitelisted",
                  record.header_offset, number, r);
        continue;
      }

      // Existing object overwritten by the later revision.
      const PdfDict* new_dict = dict_of_record(&record);

      // Indirect array carriers for /Annots or /Fields.
      if (new_dict == nullptr && record.value.type == ValueType::Array) {
        if (roles.annot_carriers.count(number) != 0) {
          const std::vector<int> old_list = array_object_numbers(
              old_record->value);
          const std::vector<int> new_list =
              array_object_numbers(record.value);
          check_append_only(old_list, new_list,
                            is_legal_new_signature_field, sink,
                            report, FindingCode::ShadowAnnotIllegalAddition,
                            number, r, "Annots");
          continue;
        }
        if (roles.field_carriers.count(number) != 0) {
          const std::vector<int> old_list = array_object_numbers(
              old_record->value);
          const std::vector<int> new_list =
              array_object_numbers(record.value);
          check_append_only(old_list, new_list,
                            is_legal_new_signature_field, sink,
                            report, FindingCode::ShadowAcroFormChanged, number,
                            r, "Fields");
          continue;
        }
      }

      if (new_dict == nullptr) {
        if (roles.reachable.count(number) != 0) {
          sink.emit(report, FindingCode::ShadowProtectedObjectOverwritten,
                    Severity::Critical,
                    "protected non-dictionary object " +
                        std::to_string(number) +
                        " overwritten in revision " + std::to_string(r),
                    record.header_offset, number, r);
        } else {
          sink.emit(report, FindingCode::ShadowUnexpectedObjectModification,
                    Severity::Critical,
                    "unexpected modification of object " +
                        std::to_string(number) + " in revision " +
                        std::to_string(r),
                    record.header_offset, number, r);
        }
        continue;
      }

      // 1. Document Catalog (/Root): only additive /DSS is allowed.
      if (number == roles.root_number) {
        const PdfDict& old_dict = *old_record->dict;
        bool root_ok = true;
        for (const PdfDictEntry& old_entry : old_dict.entries) {
          const PdfDictEntry* new_entry = new_dict->find_entry(old_entry.key);
          if (new_entry == nullptr ||
              !values_equal(old_entry.value, new_entry->value)) {
            sink.emit(report, FindingCode::ShadowRootChanged,
                      Severity::Critical,
                      "signed /Root Catalog key /" + old_entry.key +
                          " was modified or removed in revision " +
                          std::to_string(r) + " (Shadow Attack on /Root)",
                      record.header_offset, number, r);
            root_ok = false;
          }
        }
        for (const PdfDictEntry& new_entry : new_dict->entries) {
          if (old_dict.find_entry(new_entry.key) != nullptr) continue;
          if (new_entry.key == "DSS") continue;  // whitelisted DSS addition
          sink.emit(report, FindingCode::ShadowRootUnexpectedKey,
                    Severity::Critical,
                    "Catalog gained non-whitelisted key /" + new_entry.key +
                        " in revision " + std::to_string(r),
                    record.header_offset, number, r);
          root_ok = false;
        }
        (void)root_ok;
        continue;
      }

      // 2. AcroForm dictionary: /Fields may only gain new signature fields.
      if (roles.acroform_numbers.count(number) != 0) {
        const PdfDict& old_dict = *old_record->dict;
        for (const PdfDictEntry& old_entry : old_dict.entries) {
          if (old_entry.key == "Fields") continue;
          const PdfDictEntry* new_entry = new_dict->find_entry(old_entry.key);
          if (new_entry == nullptr ||
              !values_equal(old_entry.value, new_entry->value)) {
            sink.emit(report, FindingCode::ShadowAcroFormChanged,
                      Severity::Critical,
                      "signed /AcroForm key /" + old_entry.key +
                          " was modified in revision " + std::to_string(r),
                      record.header_offset, number, r);
          }
        }
        for (const PdfDictEntry& new_entry : new_dict->entries) {
          if (new_entry.key == "Fields" ||
              old_dict.find_entry(new_entry.key) != nullptr) {
            continue;
          }
          sink.emit(report, FindingCode::ShadowAcroFormChanged,
                    Severity::Critical,
                    "/AcroForm gained unexpected key /" + new_entry.key +
                        " in revision " + std::to_string(r),
                    record.header_offset, number, r);
        }
        const PdfValue* old_fields = old_dict.find("Fields");
        const PdfValue* new_fields = new_dict->find("Fields");
        const std::vector<int> old_list =
            old_fields != nullptr ? ref_list_at(pdf, *old_fields, k)
                                  : std::vector<int>();
        const std::vector<int> new_list =
            new_fields != nullptr
                ? ref_list_at(pdf, *new_fields, r)
                : std::vector<int>();
        check_append_only(old_list, new_list, is_legal_new_signature_field,
                          sink, report, FindingCode::ShadowAcroFormChanged,
                          number, r, "Fields");
        continue;
      }

      // 3. Page objects: all keys frozen except /Annots (append sig widgets).
      if (roles.page_numbers.count(number) != 0) {
        const PdfDict& old_dict = *old_record->dict;
        for (const PdfDictEntry& old_entry : old_dict.entries) {
          if (old_entry.key == "Annots") continue;
          const PdfDictEntry* new_entry = new_dict->find_entry(old_entry.key);
          if (new_entry == nullptr ||
              !values_equal(old_entry.value, new_entry->value)) {
            const FindingCode code =
                old_entry.key == "Contents"
                    ? FindingCode::ShadowPageContentsOverwritten
                    : FindingCode::ShadowPageChanged;
            sink.emit(report, code, Severity::Critical,
                      "signed page object " + std::to_string(number) +
                          " key /" + old_entry.key + " changed in revision " +
                          std::to_string(r) + " (Replace Shadow Attack)",
                      record.header_offset, number, r);
          }
        }
        for (const PdfDictEntry& new_entry : new_dict->entries) {
          if (new_entry.key == "Annots" ||
              old_dict.find_entry(new_entry.key) != nullptr) {
            continue;
          }
          sink.emit(report, FindingCode::ShadowPageChanged,
                    Severity::Critical,
                    "page object " + std::to_string(number) +
                        " gained unexpected key /" + new_entry.key +
                        " in revision " + std::to_string(r),
                    record.header_offset, number, r);
        }
        const PdfValue* old_annots = old_dict.find("Annots");
        const PdfValue* new_annots = new_dict->find("Annots");
        const std::vector<int> old_list =
            old_annots != nullptr ? ref_list_at(pdf, *old_annots, k)
                                  : std::vector<int>();
        const std::vector<int> new_list =
            new_annots != nullptr ? ref_list_at(pdf, *new_annots, r)
                                 : std::vector<int>();
        check_append_only(old_list, new_list, is_legal_new_signature_field,
                          sink, report,
                          FindingCode::ShadowAnnotIllegalAddition, number, r,
                          "Annots");
        continue;
      }

      // 4. Page content streams are frozen byte-for-byte at the snapshot.
      if (roles.content_numbers.count(number) != 0) {
        sink.emit(report, FindingCode::ShadowPageContentsOverwritten,
                  Severity::Critical,
                  "signed page /Contents stream object " +
                      std::to_string(number) +
                      " was overwritten in revision " + std::to_string(r) +
                      " (Replace Shadow Attack on page text)",
                  record.header_offset, number, r);
        continue;
      }

      // 5. Form/image XObjects and fonts are frozen.
      if (roles.xobject_numbers.count(number) != 0) {
        sink.emit(report, FindingCode::ShadowXObjectOverwritten,
                  Severity::Critical,
                  "signed /XObject object " + std::to_string(number) +
                      " was overwritten in revision " + std::to_string(r) +
                      " (Replace Shadow Attack via form/image XObject)",
                  record.header_offset, number, r);
        continue;
      }
      if (roles.font_numbers.count(number) != 0) {
        sink.emit(report, FindingCode::ShadowFontOverwritten,
                  Severity::Critical,
                  "signed font object " + std::to_string(number) +
                      " was overwritten in revision " + std::to_string(r),
                  record.header_offset, number, r);
        continue;
      }

      // 6. AcroForm field objects (including amount fields and old sig fields).
      if (roles.field_numbers.count(number) != 0) {
        sink.emit(report, FindingCode::ShadowFieldOverwritten,
                  Severity::Critical,
                  "signed AcroForm field object " + std::to_string(number) +
                      " was modified in revision " + std::to_string(r) +
                      " (field value/amount tampering or signature "
                      "replacement)",
                  record.header_offset, number, r);
        continue;
      }

      // 7. Existing annotation objects / appearance streams are frozen.
      if (roles.annot_numbers.count(number) != 0) {
        sink.emit(report, FindingCode::ShadowAnnotOverwritten,
                  Severity::Critical,
                  "signed annotation object " + std::to_string(number) +
                      " was modified in revision " + std::to_string(r) +
                      " (Hide Shadow Attack via annotation layer)",
                  record.header_offset, number, r);
        continue;
      }

      // 8. The /Pages tree itself is frozen.
      if (roles.pages_tree.count(number) != 0) {
        sink.emit(report, FindingCode::ShadowPagesOverwritten,
                  Severity::Critical,
                  "signed /Pages tree node object " + std::to_string(number) +
                      " was overwritten in revision " + std::to_string(r) +
                      " (Shadow Attack on page tree)",
                  record.header_offset, number, r);
        continue;
      }

      // 9. Any other object reachable from the signed Catalog is protected.
      if (roles.reachable.count(number) != 0) {
        sink.emit(report, FindingCode::ShadowProtectedObjectOverwritten,
                  Severity::Critical,
                  "protected signed object " + std::to_string(number) +
                      " was overwritten in revision " + std::to_string(r),
                  record.header_offset, number, r);
        continue;
      }

      // 10. Unreachable object rewritten outside the signed graph.
      sink.emit(report, FindingCode::ShadowUnexpectedObjectModification,
                Severity::Critical,
                "object " + std::to_string(number) +
                    " was modified in revision " + std::to_string(r) +
                    " without a whitelisted incremental-update purpose",
                record.header_offset, number, r);
    }
  }
}

// Compute the set of new object numbers legitimately introduced after k by
// valid later signature fields and by DSS validation information.
std::set<int> compute_allowed_new_objects(
    const ParsedPdf& pdf, const std::vector<SignatureRecord>& signatures,
    int k) {
  const int last_segment = static_cast<int>(pdf.revisions.size()) - 1;
  std::set<int> allowed;

  auto add_closure = [&](int root_number) {
    std::vector<int> stack{root_number};
    std::set<int> seen;
    while (!stack.empty()) {
      const int number = stack.back();
      stack.pop_back();
      if (seen.count(number) != 0) continue;
      const ObjectRecord* record = latest_object_at(pdf, number, last_segment);
      if (record == nullptr) continue;
      seen.insert(number);
      allowed.insert(number);
      std::set<int> refs;
      collect_refs(record->value, refs);
      for (int ref : refs) {
        if (seen.count(ref) == 0) stack.push_back(ref);
      }
    }
  };

  for (const SignatureRecord& signature : signatures) {
    if (!signature.geometry_valid || signature.revision <= k) continue;
    int earliest_segment = signature.revision;
    for (const ObjectRecord& candidate : pdf.objects) {
      if (candidate.number == signature.signature_object &&
          candidate.segment >= 0 && candidate.segment < earliest_segment) {
        earliest_segment = candidate.segment;
      }
    }
    if (earliest_segment != signature.revision) continue;
    add_closure(signature.signature_object);
    if (signature.field_object >= 0) add_closure(signature.field_object);
  }

  // DSS subtree reachable from the final Catalog /DSS entry.
  if (!pdf.revisions.empty() &&
      pdf.revisions[static_cast<std::size_t>(last_segment)].has_root) {
    const Revision& last_revision =
        pdf.revisions[static_cast<std::size_t>(last_segment)];
    const ObjectRecord* root =
        resolve_ref_at(pdf, last_revision.root_value.ref, last_segment);
    const PdfDict* root_dict = dict_of_record(root);
    if (root_dict != nullptr) {
      if (const PdfValue* dss = root_dict->find("DSS")) {
        if (dss->type == ValueType::Ref) {
          add_closure(dss->ref.number);
        } else {
          std::set<int> refs;
          collect_refs(*dss, refs);
          for (int number : refs) add_closure(number);
        }
      }
    }
  }
  return allowed;
}

}  // namespace

void audit_shadow_attacks(ParsedPdf& pdf,
                          const std::vector<SignatureRecord>& signatures,
                          Report& report) {
  if (signatures.empty() || pdf.revisions.empty()) return;

  std::set<int> audit_boundaries;
  for (const SignatureRecord& signature : signatures) {
    if (signature.revision >= 0 &&
        signature.revision < static_cast<int>(pdf.revisions.size())) {
      audit_boundaries.insert(signature.revision);
    }
  }
  if (audit_boundaries.empty()) return;

  FindingSink sink;
  for (int k : audit_boundaries) {
    const std::set<int> allowed =
        compute_allowed_new_objects(pdf, signatures, k);
    audit_snapshot(pdf, signatures, k, allowed, sink, report);
  }
}

}  // namespace pdfsec::detail
