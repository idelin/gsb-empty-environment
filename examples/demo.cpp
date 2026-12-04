#include "ptan/Analysis.h"

#include <cstdio>

int main() {
  ptan::Program program;

  // struct Node { int* payload; };
  const ptan::NodeId node = program.declareStruct("Node");
  const ptan::NodeId payload_field = program.field(node, 0U, "Node.payload");
  const ptan::NodeId value = program.declareObject("value");
  program.addressOf(payload_field, value); // node.payload = &value
  const ptan::NodeId value_ptr = program.declareVar("value_ptr");
  program.addressOf(value_ptr, value);

  const ptan::NodeId root = program.declareVar("root");
  program.addressOf(root, node); // root = &node

  const ptan::NodeId field_ptr = program.declareVar("field_ptr");
  program.gepField(field_ptr, root, 0U); // field_ptr = &root->payload

  const ptan::NodeId loaded = program.declareVar("loaded");
  program.load(loaded, field_ptr); // loaded = root->payload

  // Function pointer callback.
  ptan::FunctionHandle apply = program.declareFunctionVars("apply", 1U);
  program.load(apply.ret, apply.params[0]); // return *arg
  const ptan::NodeId callback = program.declareVar("callback");
  program.addressOf(callback, apply.object);
  const ptan::NodeId call_result = program.declareVar("call_result");
  program.call(call_result, callback, {field_ptr});

  ptan::Analysis analysis(program);
  analysis.run();

  std::printf("loaded points-to:");
  for (ptan::NodeId id : analysis.pointsToList(loaded)) {
    std::printf(" %u", id);
  }
  std::printf("\ncall_result points-to:");
  for (ptan::NodeId id : analysis.pointsToList(call_result)) {
    std::printf(" %u", id);
  }
  std::printf("\nloaded vs value_ptr: %s\n",
              ptan::toString(analysis.alias(loaded, value_ptr)));

  const ptan::ClosureReport closure = analysis.verifyClosure();
  std::printf("closure verified: %s\n", closure.ok ? "yes" : "no");
  std::printf("offline SCC groups=%llu collapsed=%llu; "
              "online cycles=%llu collapsed nodes=%llu; "
              "call resolutions=%llu\n",
              static_cast<unsigned long long>(
                  analysis.stats().offlineSccGroups),
              static_cast<unsigned long long>(
                  analysis.stats().offlineNodesCollapsed),
              static_cast<unsigned long long>(
                  analysis.stats().onlineCyclesFound),
              static_cast<unsigned long long>(
                  analysis.stats().onlineNodesCollapsed),
              static_cast<unsigned long long>(
                  analysis.stats().callResolutions));
  return closure.ok ? 0 : 1;
}
