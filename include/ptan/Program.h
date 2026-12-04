#ifndef PTAN_PROGRAM_H
#define PTAN_PROGRAM_H

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace ptan {

// Every location that can carry a pointer value shares one id space:
// pointer variables, allocation/object roots, struct field slots and the
// folded element slot of an array. Function objects are targets too and
// carry their signature so indirect calls can be wired.
using NodeId = uint32_t;

constexpr NodeId INVALID_NODE = UINT32_MAX;

enum class NodeKind : uint8_t {
  Variable,       // a named pointer variable / parameter / return slot
  Object,         // a base memory object (allocation site, struct, array)
  Field,          // a precise struct field slot: (base, field_index)
  ArrayElement,   // folded array element slot: all indices share one
  Function        // a function entry as an addressable target
};

enum class ObjectKind : uint8_t {
  Scalar,   // ordinary scalar / pointer-typed storage
  Struct,   // aggregate with distinguished field offsets
  Array,    // array whose elements are folded into one slot
  Heap,     // heap allocation site
  Global    // global / static allocation
};

struct NodeInfo {
  std::string name;
  NodeKind kind = NodeKind::Variable;
  ObjectKind objectKind = ObjectKind::Scalar;
  NodeId base = INVALID_NODE; // owning base object for Field/ArrayElement
  uint32_t fieldIndex = 0;    // struct field index (GEP constant index)
};

// Signature attached to a function object node. Parameter and return
// slots are ordinary nodes in the global id space; the body is modeled
// by the same constraint set, while call sites wire actuals to formals.
struct FunctionInfo {
  std::string name;
  NodeId object = INVALID_NODE;
  std::vector<NodeId> params;
  NodeId ret = INVALID_NODE;
};

// p = &o
struct AddressOfConstraint {
  NodeId dst = INVALID_NODE;
  NodeId target = INVALID_NODE;
};

// dst = src   (inclusion edge src -> dst)
struct CopyConstraint {
  NodeId dst = INVALID_NODE;
  NodeId src = INVALID_NODE;
};

// dst = *ptr  (dynamic edges o -> dst for every o in pts(ptr))
struct LoadConstraint {
  NodeId dst = INVALID_NODE;
  NodeId ptr = INVALID_NODE;
};

// *ptr = src  (dynamic edges src -> o for every o in pts(ptr))
struct StoreConstraint {
  NodeId ptr = INVALID_NODE;
  NodeId src = INVALID_NODE;
};

// dst = &basePtr->field_index  (struct field-sensitive GEP)
// When arrayFold is true every array index maps to the single folded
// ArrayElement slot of the resolved base.
struct GepConstraint {
  NodeId dst = INVALID_NODE;
  NodeId basePtr = INVALID_NODE;
  uint32_t fieldIndex = 0;
  bool arrayFold = false;
};

// result = callee(args...) through a function pointer. The callee's
// points-to set is discovered dynamically; each resolved function adds
// formal-parameter and return-value inclusion edges.
struct CallConstraint {
  NodeId result = INVALID_NODE;
  NodeId callee = INVALID_NODE;
  std::vector<NodeId> args;
};

struct FunctionHandle {
  NodeId object = INVALID_NODE;
  std::vector<NodeId> params;
  NodeId ret = INVALID_NODE;
};

// Mutable constraint program built by an embedding front-end or test.
// The analysis runs on a fully built program; field slots may still be
// interned lazily while GEP constraints are resolved.
class Program {
public:
  NodeId declareVar(std::string name = {}) {
    return addNode(NodeInfo{std::move(name), NodeKind::Variable,
                            ObjectKind::Scalar, INVALID_NODE, 0U});
  }

  NodeId declareObject(std::string name,
                        ObjectKind kind = ObjectKind::Scalar) {
    return addNode(NodeInfo{std::move(name), NodeKind::Object, kind,
                            INVALID_NODE, 0U});
  }

  NodeId declareStruct(std::string name) {
    return declareObject(std::move(name), ObjectKind::Struct);
  }

  NodeId declareArray(std::string name) {
    return declareObject(std::move(name), ObjectKind::Array);
  }

  // Registers a function object with caller-provided parameter/return
  // nodes (typically created with declareVar). Returns the function
  // object node whose address is taken by function pointers.
  NodeId declareFunction(std::string name, std::vector<NodeId> params,
                         NodeId ret) {
    NodeId object = addNode(NodeInfo{name, NodeKind::Function,
                                     ObjectKind::Scalar, INVALID_NODE, 0U});
    FunctionInfo info;
    info.name = std::move(name);
    info.object = object;
    info.params = std::move(params);
    info.ret = ret;
    functions_.emplace(object, std::move(info));
    return object;
  }

  // Convenience: creates the function object together with fresh
  // parameter slots and a return slot.
  FunctionHandle declareFunctionVars(std::string name, uint32_t paramCount) {
    FunctionHandle handle;
    handle.params.reserve(paramCount);
    for (uint32_t i = 0; i < paramCount; ++i) {
      handle.params.push_back(declareVar(name + ".arg" + std::to_string(i)));
    }
    handle.ret = declareVar(name + ".ret");
    handle.object =
        declareFunction(name, handle.params, handle.ret);
    return handle;
  }

  // Returns the precise field slot (base, fieldIndex), creating it once.
  NodeId field(NodeId base, uint32_t fieldIndex, std::string name = {}) {
    const uint64_t key = fieldKey(base, fieldIndex);
    auto it = fieldMap_.find(key);
    if (it != fieldMap_.end()) {
      return it->second;
    }
    if (name.empty()) {
      name = nodeName(base) + ".f" + std::to_string(fieldIndex);
    }
    NodeId id = addNode(NodeInfo{std::move(name), NodeKind::Field,
                                 ObjectKind::Scalar, base, fieldIndex});
    fieldMap_.emplace(key, id);
    return id;
  }

  // Returns the single folded element slot of an array base.
  NodeId arrayElement(NodeId arrayBase, std::string name = {}) {
    auto it = arrayMap_.find(static_cast<uint64_t>(arrayBase));
    if (it != arrayMap_.end()) {
      return it->second;
    }
    if (name.empty()) {
      name = nodeName(arrayBase) + "[]";
    }
    NodeId id = addNode(NodeInfo{std::move(name), NodeKind::ArrayElement,
                                 ObjectKind::Array, arrayBase, 0U});
    arrayMap_.emplace(static_cast<uint64_t>(arrayBase), id);
    return id;
  }

  void addressOf(NodeId dst, NodeId target) {
    addr_.push_back(AddressOfConstraint{dst, target});
  }

  void copy(NodeId dst, NodeId src) {
    copies_.push_back(CopyConstraint{dst, src});
  }

  void load(NodeId dst, NodeId ptr) {
    loads_.push_back(LoadConstraint{dst, ptr});
  }

  void store(NodeId ptr, NodeId src) {
    stores_.push_back(StoreConstraint{ptr, src});
  }

  void gepField(NodeId dst, NodeId basePtr, uint32_t fieldIndex) {
    geps_.push_back(GepConstraint{dst, basePtr, fieldIndex, false});
  }

  void gepArray(NodeId dst, NodeId arrayPtr) {
    geps_.push_back(GepConstraint{dst, arrayPtr, 0U, true});
  }

  void call(NodeId result, NodeId callee, std::vector<NodeId> args) {
    calls_.push_back(CallConstraint{result, callee, std::move(args)});
  }

  // Resolves a GEP target while solving, interning the slot on demand.
  NodeId internField(NodeId base, uint32_t fieldIndex, bool arrayFold) {
    if (arrayFold) {
      return arrayElement(base);
    }
    return field(base, fieldIndex);
  }

  NodeId findField(NodeId base, uint32_t fieldIndex, bool arrayFold) const {
    if (arrayFold) {
      auto it = arrayMap_.find(static_cast<uint64_t>(base));
      return it == arrayMap_.end() ? INVALID_NODE : it->second;
    }
    auto it = fieldMap_.find(fieldKey(base, fieldIndex));
    return it == fieldMap_.end() ? INVALID_NODE : it->second;
  }

  const FunctionInfo *findFunction(NodeId object) const {
    auto it = functions_.find(object);
    return it == functions_.end() ? nullptr : &it->second;
  }

  uint32_t nodeCount() const {
    return static_cast<uint32_t>(nodes_.size());
  }

  const NodeInfo &node(NodeId id) const { return nodes_[id]; }
  const std::vector<NodeInfo> &nodes() const { return nodes_; }

  const std::vector<AddressOfConstraint> &addressOfConstraints() const {
    return addr_;
  }
  const std::vector<CopyConstraint> &copyConstraints() const {
    return copies_;
  }
  const std::vector<LoadConstraint> &loadConstraints() const {
    return loads_;
  }
  const std::vector<StoreConstraint> &storeConstraints() const {
    return stores_;
  }
  const std::vector<GepConstraint> &gepConstraints() const {
    return geps_;
  }
  const std::vector<CallConstraint> &callConstraints() const {
    return calls_;
  }

private:
  static uint64_t fieldKey(NodeId base, uint32_t fieldIndex) {
    return (static_cast<uint64_t>(base) << 32) |
           static_cast<uint64_t>(fieldIndex);
  }

  NodeId addNode(NodeInfo info) {
    const NodeId id = static_cast<NodeId>(nodes_.size());
    nodes_.push_back(std::move(info));
    return id;
  }

  std::string nodeName(NodeId id) const {
    if (id < nodes_.size() && !nodes_[id].name.empty()) {
      return nodes_[id].name;
    }
    return "node" + std::to_string(id);
  }

  std::vector<NodeInfo> nodes_;
  std::unordered_map<uint64_t, NodeId> fieldMap_;
  std::unordered_map<uint64_t, NodeId> arrayMap_;
  std::unordered_map<NodeId, FunctionInfo> functions_;
  std::vector<AddressOfConstraint> addr_;
  std::vector<CopyConstraint> copies_;
  std::vector<LoadConstraint> loads_;
  std::vector<StoreConstraint> stores_;
  std::vector<GepConstraint> geps_;
  std::vector<CallConstraint> calls_;
};

} // namespace ptan

#endif // PTAN_PROGRAM_H
