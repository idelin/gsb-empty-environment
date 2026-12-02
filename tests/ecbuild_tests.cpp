#include "ecbuild/ecbuild.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;

[[noreturn]] void fail(const std::string& message, const char* file, int line) {
  throw std::runtime_error(std::string(file) + ":" + std::to_string(line) +
                           ": " + message);
}

#define CHECK(condition)                                                     \
  do {                                                                       \
    if (!(condition)) {                                                      \
      fail("check failed: " #condition, __FILE__, __LINE__);                 \
    }                                                                        \
  } while (false)

#define CHECK_EQ(actual, expected)                                           \
  do {                                                                       \
    const auto& actualValue = (actual);                                      \
    const auto& expectedValue = (expected);                                  \
    if (!(actualValue == expectedValue)) {                                   \
      fail("check failed: " #actual " == " #expected, __FILE__, __LINE__);   \
    }                                                                        \
  } while (false)

struct TempDir {
  explicit TempDir(const std::string& label) {
    const char* environment = std::getenv("TMPDIR");
    fs::path base =
        environment != nullptr && *environment != '\0'
            ? fs::path(environment)
            : fs::current_path();
    fs::create_directories(base);

    static std::atomic<unsigned> counter{0};
    const auto suffix =
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
        "-" + std::to_string(counter.fetch_add(1));
    path = base / ("ecbuild-" + label + "-" + suffix);
    fs::create_directories(path);
  }

  ~TempDir() {
    std::error_code error;
    fs::remove_all(path, error);
  }

  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  fs::path path;
};

std::string readFile(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    fail("cannot read " + path.string(), __FILE__, __LINE__);
  }
  return std::string(std::istreambuf_iterator<char>(input),
                     std::istreambuf_iterator<char>());
}

void writeFile(const fs::path& path, const std::string& contents) {
  fs::create_directories(path.parent_path());
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    fail("cannot write " + path.string(), __FILE__, __LINE__);
  }
  output << contents;
  if (!output) {
    fail("failed while writing " + path.string(), __FILE__, __LINE__);
  }
}

std::string stripLineComments(const std::string& contents) {
  std::string result;
  std::size_t start = 0;
  while (start <= contents.size()) {
    const std::size_t end = contents.find('\n', start);
    const std::size_t stop =
        end == std::string::npos ? contents.size() : end;
    const std::string line = contents.substr(start, stop - start);
    const std::size_t first =
        line.find_first_not_of(" \t\r");
    if (first != std::string::npos && line.compare(first, 2, "//") != 0) {
      result += line;
      if (end != std::string::npos) {
        result.push_back('\n');
      }
    }
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  return result;
}

std::vector<std::string> includes(const std::string& source) {
  std::vector<std::string> result;
  std::size_t start = 0;
  while (start <= source.size()) {
    const std::size_t end = source.find('\n', start);
    const std::size_t stop =
        end == std::string::npos ? source.size() : end;
    const std::string line = source.substr(start, stop - start);
    const std::size_t marker = line.find("#include \"");
    if (marker != std::string::npos) {
      const std::size_t nameStart = marker + std::string("#include \"").size();
      const std::size_t nameEnd = line.find('"', nameStart);
      if (nameEnd != std::string::npos) {
        result.push_back(line.substr(nameStart, nameEnd - nameStart));
      }
    }
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  return result;
}

void expectActions(const ecbuild::BuildResult& result,
                   const std::set<std::string>& expected) {
  std::set<std::string> actual(result.executedActions.begin(),
                               result.executedActions.end());
  CHECK_EQ(actual.size(), expected.size());
  CHECK_EQ(actual, expected);
}

void testDigestAndDepfile() {
  TempDir temporary("utilities");
  const fs::path file = temporary.path / "data.txt";
  writeFile(file, "alpha");

  const auto first = ecbuild::digestFile(file);
  CHECK(first.has_value());
  CHECK_EQ(*first, ecbuild::digest(std::string("alpha")));
  CHECK_EQ(ecbuild::digest(std::string("")),
           std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));

  writeFile(file, "beta");
  const auto second = ecbuild::digestFile(file);
  CHECK(second.has_value());
  CHECK(*first != *second);

  const std::string depfile =
      "module.o: src.c include/a.h \\\n"
      "  include/b\\ c.h\n";
  const ecbuild::Depfile parsed = ecbuild::parseMakeDepfile(depfile);
  CHECK_EQ(parsed.targets.size(), std::size_t{1});
  CHECK_EQ(parsed.targets[0], std::string("module.o"));
  CHECK_EQ(parsed.prerequisites.size(), std::size_t{3});
  CHECK_EQ(parsed.prerequisites[0], std::string("src.c"));
  CHECK_EQ(parsed.prerequisites[1], std::string("include/a.h"));
  CHECK_EQ(parsed.prerequisites[2], std::string("include/b c.h"));
}

void testGraphRejectsStaticAndDynamicCycles() {
  ecbuild::DynamicDependencyGraph graph;
  graph.addAction({"A", {"b.file"}, {"a.file"}});

  bool threw = false;
  try {
    graph.addAction({"B", {"a.file"}, {"b.file"}});
  } catch (const ecbuild::DependencyCycleError& error) {
    threw = true;
    CHECK(std::string(error.what()).find("cycle") != std::string::npos);
  }
  CHECK(threw);
  CHECK_EQ(graph.actions().size(), std::size_t{1});
  CHECK(!graph.findAction("B").has_value());

  graph.addAction({"C", {"src.c"}, {"c.out"}});
  graph.addAction({"D", {"c.out"}, {"d.out"}});
  const auto c = graph.findAction("C");
  const auto d = graph.findFile("d.out");
  CHECK(c.has_value());
  CHECK(d.has_value());

  threw = false;
  try {
    graph.addDynamicDependency(*c, *d);
  } catch (const ecbuild::DependencyCycleError& error) {
    threw = true;
    CHECK(std::string(error.what()).find("cycle") != std::string::npos);
  }
  CHECK(threw);
  CHECK(graph.action(*c).dynamicInputs.empty());
}

struct DepfileScenario {
  ecbuild::BuildEngine engine;
  ecbuild::ActionId mainCompile = ecbuild::invalidNode;
  fs::path source;
  fs::path header;
  fs::path object;
  fs::path binary;
};

std::unique_ptr<DepfileScenario> makeDepfileScenario(const fs::path& root) {
  auto scenario = std::make_unique<DepfileScenario>();
  scenario->source = root / "main.src";
  scenario->header = root / "a.h";
  scenario->object = root / "main.obj";
  scenario->binary = root / "app.bin";
  const fs::path utilSource = root / "util.src";
  const fs::path utilObject = root / "util.obj";
  const fs::path depfile = root / "main.d";

  writeFile(scenario->source,
            "#include \"a.h\"\n"
            "int main() { return value(); }\n"
            "// original comment\n");
  writeFile(scenario->header,
            "int value() { return 1; }\n"
            "// header comment\n");
  writeFile(utilSource, "int util() { return 7; }\n");

  const std::string sourcePath = scenario->source.string();
  const std::string headerPath = scenario->header.string();
  const std::string objectPath = scenario->object.string();
  const std::string depfilePath = depfile.string();

  ecbuild::ActionSpec compile;
  compile.name = "compile-main";
  compile.inputs = {sourcePath};
  compile.outputs = {objectPath};
  compile.depfiles = {depfilePath};
  compile.run = [sourcePath, objectPath, depfilePath](ecbuild::ActionContext&) {
    const std::string source = readFile(sourcePath);
    std::string normalized = stripLineComments(source);
    std::string depfile = objectPath + ": " + sourcePath;
    for (const std::string& include : includes(source)) {
      const fs::path resolved = fs::path(sourcePath).parent_path() / include;
      normalized += "\nheader:" + stripLineComments(readFile(resolved));
      depfile += " " + resolved.string();
    }
    depfile += "\n";
    writeFile(objectPath, normalized);
    writeFile(depfilePath, depfile);
  };
  scenario->mainCompile = scenario->engine.addAction(std::move(compile));

  ecbuild::ActionSpec util;
  util.name = "compile-util";
  util.inputs = {utilSource.string()};
  util.outputs = {utilObject.string()};
  util.run = [source = utilSource.string(),
              output = utilObject.string()](ecbuild::ActionContext&) {
    writeFile(output, stripLineComments(readFile(source)));
  };
  scenario->engine.addAction(std::move(util));

  ecbuild::ActionSpec link;
  link.name = "link";
  link.inputs = {objectPath, utilObject.string()};
  link.outputs = {scenario->binary.string()};
  link.run = [first = objectPath, second = utilObject.string(),
              output = scenario->binary.string()](ecbuild::ActionContext&) {
    writeFile(output, "LINKED\n" + readFile(first) + "\n" + readFile(second));
  };
  scenario->engine.addAction(std::move(link));
  return scenario;
}

void testDepfileEarlyCutoffAcrossRounds() {
  TempDir temporary("early-cutoff");
  auto scenario = makeDepfileScenario(temporary.path);

  auto result = scenario->engine.build();
  CHECK(result.success);
  expectActions(result, {"compile-main", "compile-util", "link"});

  result = scenario->engine.build();
  CHECK(result.success);
  CHECK_EQ(result.actionsExecuted, std::size_t{0});

  const std::string binaryBefore = readFile(scenario->binary);
  const std::string objectBefore = readFile(scenario->object);

  writeFile(scenario->source,
            "#include \"a.h\"\n"
            "int main() { return value(); }\n"
            "// another comment, no code change\n");
  result = scenario->engine.build();
  CHECK(result.success);
  expectActions(result, {"compile-main"});
  CHECK_EQ(result.actionsSkipped, std::size_t{1});
  CHECK_EQ(readFile(scenario->object), objectBefore);
  CHECK_EQ(readFile(scenario->binary), binaryBefore);
  CHECK_EQ(scenario->engine.graph().action(scenario->mainCompile).dynamicInputs.size(),
           std::size_t{1});

  writeFile(scenario->header,
            "int value() { return 1; }\n"
            "// header comment changed only\n");
  result = scenario->engine.build();
  CHECK(result.success);
  expectActions(result, {"compile-main"});
  CHECK_EQ(readFile(scenario->object), objectBefore);
  CHECK_EQ(readFile(scenario->binary), binaryBefore);

  writeFile(scenario->header, "int value() { return 2; }\n");
  result = scenario->engine.build();
  CHECK(result.success);
  expectActions(result, {"compile-main", "link"});
  CHECK_EQ(readFile(scenario->binary) == binaryBefore, false);
}

struct SwitchScenario {
  ecbuild::BuildEngine engine;
  ecbuild::ActionId compile = ecbuild::invalidNode;
  fs::path source;
  fs::path headerA;
  fs::path headerB;
  fs::path object;
  fs::path binary;
};

std::unique_ptr<SwitchScenario> makeSwitchScenario(const fs::path& root,
                                                   bool initializeInputs = true) {
  auto scenario = std::make_unique<SwitchScenario>();
  scenario->source = root / "feature.src";
  scenario->headerA = root / "a.h";
  scenario->headerB = root / "b.h";
  scenario->object = root / "feature.o";
  scenario->binary = root / "feature.bin";

  if (initializeInputs) {
    writeFile(scenario->source,
              "#include \"a.h\"\n"
              "int feature() { return VALUE; }\n");
    writeFile(scenario->headerA,
              "#define VALUE 1\n"
              "// A header\n");
    writeFile(scenario->headerB,
              "#define VALUE 2\n"
              "// B header\n");
  }

  ecbuild::ActionSpec compile;
  compile.name = "compile-feature";
  compile.inputs = {scenario->source.string()};
  compile.outputs = {scenario->object.string()};
  compile.run = [source = scenario->source.string(),
                 output = scenario->object.string(),
                 root = root.string()](ecbuild::ActionContext& context) {
    const std::string text = readFile(source);
    std::string result = stripLineComments(text);
    for (const std::string& include : includes(text)) {
      const fs::path resolved = fs::path(root) / include;
      context.addDependency(resolved.string());
      result += "\nheader:" + stripLineComments(readFile(resolved));
    }
    writeFile(output, result);
  };
  scenario->compile = scenario->engine.addAction(std::move(compile));

  ecbuild::ActionSpec link;
  link.name = "link-feature";
  link.inputs = {scenario->object.string()};
  link.outputs = {scenario->binary.string()};
  link.run = [object = scenario->object.string(),
              output = scenario->binary.string()](ecbuild::ActionContext&) {
    writeFile(output, "FEATURE\n" + readFile(object));
  };
  scenario->engine.addAction(std::move(link));
  return scenario;
}

void testDynamicHeaderSwitchAndCleanEquivalence() {
  TempDir temporary("dynamic-switch");
  auto scenario = makeSwitchScenario(temporary.path);

  auto result = scenario->engine.build();
  CHECK(result.success);
  expectActions(result, {"compile-feature", "link-feature"});
  CHECK_EQ(scenario->engine.graph().action(scenario->compile).dynamicInputs.size(),
           std::size_t{1});

  writeFile(scenario->source,
            "#include \"b.h\"\n"
            "int feature() { return VALUE; }\n");
  result = scenario->engine.build();
  CHECK(result.success);
  expectActions(result, {"compile-feature", "link-feature"});
  CHECK_EQ(scenario->engine.graph().action(scenario->compile).dynamicInputs.size(),
           std::size_t{1});

  writeFile(scenario->headerA,
            "#define VALUE 1\n"
            "// A changed but is no longer a dependency\n");
  result = scenario->engine.build();
  CHECK(result.success);
  CHECK_EQ(result.actionsExecuted, std::size_t{0});

  writeFile(scenario->headerB,
            "#define VALUE 2\n"
            "// B comment only\n");
  result = scenario->engine.build();
  CHECK(result.success);
  expectActions(result, {"compile-feature"});
  CHECK_EQ(result.actionsSkipped, std::size_t{1});

  writeFile(scenario->headerB, "#define VALUE 3\n");
  result = scenario->engine.build();
  CHECK(result.success);
  expectActions(result, {"compile-feature", "link-feature"});

  const std::string incrementalBinary = readFile(scenario->binary);
  const std::string incrementalObject = readFile(scenario->object);

  fs::remove(scenario->binary);
  fs::remove(scenario->object);
  auto clean = makeSwitchScenario(temporary.path, false);
  auto cleanResult = clean->engine.build();
  CHECK(cleanResult.success);
  expectActions(cleanResult, {"compile-feature", "link-feature"});
  CHECK_EQ(readFile(clean->object), incrementalObject);
  CHECK_EQ(readFile(clean->binary), incrementalBinary);
}

void testDynamicCycleInjectionAndRecovery() {
  TempDir temporary("cycle-injection");
  const fs::path source = temporary.path / "input.txt";
  const fs::path aOut = temporary.path / "a.out";
  const fs::path bOut = temporary.path / "b.out";
  writeFile(source, "one\n");

  ecbuild::BuildEngine engine(2);
  std::atomic<bool> injectCycle{false};

  ecbuild::ActionSpec actionA;
  actionA.name = "action-a";
  actionA.inputs = {source.string()};
  actionA.outputs = {aOut.string()};
  actionA.run = [source = source.string(), output = aOut.string(),
                 cycle = bOut.string(),
                 inject = &injectCycle](ecbuild::ActionContext& context) {
    writeFile(output, "A:" + readFile(source));
    if (inject->load()) {
      context.addDependency(cycle);
    }
  };
  engine.addAction(std::move(actionA));

  ecbuild::ActionSpec actionB;
  actionB.name = "action-b";
  actionB.inputs = {aOut.string()};
  actionB.outputs = {bOut.string()};
  actionB.run = [input = aOut.string(),
                 output = bOut.string()](ecbuild::ActionContext&) {
    writeFile(output, "B:" + readFile(input));
  };
  engine.addAction(std::move(actionB));

  auto result = engine.build();
  CHECK(result.success);
  expectActions(result, {"action-a", "action-b"});

  injectCycle.store(true);
  writeFile(source, "two\n");
  result = engine.build();
  CHECK(!result.success);
  CHECK(result.cycleDetected);
  CHECK(result.error.find("cycle") != std::string::npos);
  CHECK_EQ(readFile(bOut), std::string("B:A:one\n"));

  injectCycle.store(false);
  writeFile(source, "three\n");
  result = engine.build();
  CHECK(result.success);
  expectActions(result, {"action-a", "action-b"});
  CHECK_EQ(readFile(bOut), std::string("B:A:three\n"));
}

void testParallelTopologicalDispatch() {
  TempDir temporary("parallel");
  const fs::path leftSource = temporary.path / "left.src";
  const fs::path rightSource = temporary.path / "right.src";
  const fs::path leftObject = temporary.path / "left.o";
  const fs::path rightObject = temporary.path / "right.o";
  const fs::path binary = temporary.path / "parallel.bin";

  writeFile(leftSource, "left");
  writeFile(rightSource, "right");

  ecbuild::BuildEngine engine(4);
  std::atomic<int> completed{0};

  auto addCompile = [&](const std::string& name, const fs::path& source,
                        const fs::path& output) {
    ecbuild::ActionSpec spec;
    spec.name = name;
    spec.inputs = {source.string()};
    spec.outputs = {output.string()};
    spec.run = [source = source.string(), output = output.string(),
                completed = &completed](ecbuild::ActionContext&) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      writeFile(output, readFile(source));
      completed->fetch_add(1);
    };
    engine.addAction(std::move(spec));
  };

  addCompile("left-compile", leftSource, leftObject);
  addCompile("right-compile", rightSource, rightObject);

  ecbuild::ActionSpec link;
  link.name = "parallel-link";
  link.inputs = {leftObject.string(), rightObject.string()};
  link.outputs = {binary.string()};
  link.run = [left = leftObject.string(), right = rightObject.string(),
              output = binary.string(),
              completed = &completed](ecbuild::ActionContext&) {
    if (completed->load() != 2) {
      throw std::runtime_error("link started before all inputs were produced");
    }
    writeFile(output, readFile(left) + "|" + readFile(right));
  };
  engine.addAction(std::move(link));

  auto result = engine.build();
  CHECK(result.success);
  expectActions(result, {"left-compile", "right-compile", "parallel-link"});
  CHECK_EQ(readFile(binary), std::string("left|right"));
}

struct GeneratedHeaderScenario {
  ecbuild::BuildEngine engine;
  fs::path source;
  fs::path generatedHeader;
  fs::path object;
};

struct GeneratedHeaderSignal {
  std::atomic<bool> generatorStarted{false};
  std::atomic<bool> compilerObservedInput{false};
};

std::unique_ptr<GeneratedHeaderScenario>
makeGeneratedHeaderScenario(const fs::path& root, bool initializeInputs = true) {
  auto scenario = std::make_unique<GeneratedHeaderScenario>();
  scenario->source = root / "generated.src";
  scenario->generatedHeader = root / "schema.h";
  scenario->object = root / "generated.o";

  if (initializeInputs) {
  writeFile(scenario->source,
              "#include \"schema.h\"\n"
              "int generated() { return SCHEMA_VALUE; }\n");
  }

  auto signal = std::make_shared<GeneratedHeaderSignal>();

  ecbuild::ActionSpec generate;
  generate.name = "generate-header";
  generate.outputs = {scenario->generatedHeader.string()};
  generate.run = [header = scenario->generatedHeader.string(),
                  signal = signal](ecbuild::ActionContext&) {
    signal->generatorStarted.store(true);
    for (int attempt = 0;
         attempt < 2000 && !signal->compilerObservedInput.load(); ++attempt) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    writeFile(header, "#define SCHEMA_VALUE 42\n");
  };
  scenario->engine.addAction(std::move(generate));

  // Deliberately no static dependency on schema.h: the compiler action
  // discovers it while running, so the scheduler must repair the race.
  ecbuild::ActionSpec compile;
  compile.name = "compile-generated";
  compile.inputs = {scenario->source.string()};
  compile.outputs = {scenario->object.string()};
  compile.run = [source = scenario->source.string(),
                 header = scenario->generatedHeader.string(),
                 output = scenario->object.string(),
                 signal = signal](ecbuild::ActionContext& context) {
    for (int attempt = 0;
         attempt < 2000 && !signal->generatorStarted.load(); ++attempt) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    context.addDependency(header);
    const std::string sourceText = readFile(source);
    const std::string headerText =
        fs::exists(header) ? readFile(header) : std::string("<missing>\n");
    signal->compilerObservedInput.store(true);
    writeFile(output, stripLineComments(sourceText) +
                          "\nheader:" + stripLineComments(headerText));
  };
  scenario->engine.addAction(std::move(compile));
  return scenario;
}

void testLateGeneratedHeaderDependency() {
  TempDir temporary("generated-header");
  auto scenario = makeGeneratedHeaderScenario(temporary.path);

  auto result = scenario->engine.build();
  CHECK(result.success);
  // compile-generated runs twice: once before the generated header exists,
  // then again after the scheduler learns the generated dependency.
  CHECK_EQ(result.actionsExecuted, std::size_t{3});
  CHECK_EQ(readFile(scenario->object),
           std::string("#include \"schema.h\"\n"
                       "int generated() { return SCHEMA_VALUE; }\n"
                       "\n"
                       "header:#define SCHEMA_VALUE 42\n"));

  result = scenario->engine.build();
  CHECK(result.success);
  CHECK_EQ(result.actionsExecuted, std::size_t{0});

  const std::string incremental = readFile(scenario->object);
  fs::remove(scenario->object);
  fs::remove(scenario->generatedHeader);
  auto clean = makeGeneratedHeaderScenario(temporary.path, false);
  auto cleanResult = clean->engine.build();
  CHECK(cleanResult.success);
  CHECK_EQ(readFile(clean->object), incremental);
}

} // namespace

int main() {
  try {
    testDigestAndDepfile();
    testGraphRejectsStaticAndDynamicCycles();
    testDepfileEarlyCutoffAcrossRounds();
    testDynamicHeaderSwitchAndCleanEquivalence();
    testDynamicCycleInjectionAndRecovery();
    testParallelTopologicalDispatch();
    testLateGeneratedHeaderDependency();
    std::cout << "all ecbuild tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "test failure: " << error.what() << "\n";
    return 1;
  }
}
