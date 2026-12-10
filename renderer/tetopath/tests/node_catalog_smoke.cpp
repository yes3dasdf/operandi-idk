// tetopath - node catalog gate (docs/design/45).
//
// The Add Node menu is only useful if the file behind it is honest. This test
// pins the strict reader contract (format/version, ids, links, channels), the
// text round-trip used by export, and the committed catalog: every enabled
// entry has a node or a command, every chain link resolves, and the library
// chains the app ships are present.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "tetopath/node_catalog.h"

using namespace tetopath;

namespace {

int checks = 0;

void ok(const bool condition, const char* what) {
  ++checks;
  if (!condition) {
    std::printf("FAIL %d: %s\n", checks, what);
    std::exit(1);
  }
}

}  // namespace

int main() {
  const std::string valid = R"XML(<?xml version="1.0" encoding="utf-8"?>
<node-catalog format="tetopath-node-catalog" version="1" label="Add Node">
  <group id="g" label="Group">
    <entry id="one" label="One">
      <node id="n" type="TexConstant" name="Color">
        <channel name="value" type="color" value="0.2 0.4 0.6"/>
      </node>
    </entry>
    <chain id="two" label="Two">
      <node id="tex" type="TexNoise" name="Noise"/>
      <node id="mat" type="Material" name="Material"/>
      <link from="tex" from-channel="output" to="mat" to-channel="roughness"/>
    </chain>
    <entry id="off" label="Disabled" enabled="false" reason="not fitted"/>
  </group>
</node-catalog>
)XML";

  NodeCatalog catalog;
  std::string error;
  ok(catalog.parse_from_text(valid, &error), "valid catalog parses");
  ok(error.empty(), "successful parse leaves no error");
  ok(catalog.entry_count() == 3, "entry count");
  ok(catalog.find("one") != nullptr, "single entry is findable");
  ok(catalog.find("one")->nodes.size() == 1, "single entry has one node");
  ok(catalog.find("one")->nodes[0].channels.size() == 1, "channel parsed");
  ok(catalog.find("one")->nodes[0].channels[0].value.type == Channel::kColor,
     "channel type preserved");
  ok(catalog.find("two") != nullptr && catalog.find("two")->is_chain(),
     "chain detected");
  ok(catalog.find("two")->links.size() == 1, "chain link parsed");
  ok(catalog.find("off") != nullptr && !catalog.find("off")->enabled,
     "disabled placeholder preserved");
  ok(catalog.find("off")->reason == "not fitted", "disabled reason preserved");

  NodeCatalog round_trip;
  ok(round_trip.parse_from_text(catalog.dump_to_text(), &error),
     "dump round-trips");
  ok(round_trip.entry_count() == catalog.entry_count(),
     "round-trip entry count");
  ok(round_trip.find("two")->links.size() == 1, "round-trip link count");
  ok(round_trip.find("off")->reason == "not fitted",
     "round-trip disabled reason");

  const auto rejects = [](const std::string& text, const char* what) {
    NodeCatalog rejected;
    std::string why;
    ok(!rejected.parse_from_text(text, &why) && !why.empty(), what);
  };

  rejects(
      "<node-catalog format=\"wrong\" version=\"1\"><group id=\"g\"/></node-catalog>",
      "wrong format rejected");
  rejects(
      "<node-catalog format=\"tetopath-node-catalog\" version=\"2\"><group id=\"g\"/></node-catalog>",
      "wrong version rejected");
  rejects(
      "<node-catalog format=\"tetopath-node-catalog\" version=\"1\">"
      "<group id=\"g\"><entry id=\"e\" label=\"E\">"
      "<node id=\"n\" type=\"T\"/>"
      "<link from=\"n\" to=\"missing\" to-channel=\"x\"/>"
      "</entry></group></node-catalog>",
      "dangling link rejected");
  rejects(
      "<node-catalog format=\"tetopath-node-catalog\" version=\"1\">"
      "<group id=\"g\"><entry id=\"e\" label=\"E\"><node id=\"n\" type=\"T\"/>"
      "</entry><entry id=\"e\" label=\"Again\"><node id=\"m\" type=\"T\"/>"
      "</entry></group></node-catalog>",
      "duplicate entry id rejected");
  rejects(
      "<node-catalog format=\"tetopath-node-catalog\" version=\"1\">"
      "<group id=\"g\"><entry id=\"e\" label=\"E\"><node id=\"n\" type=\"T\">"
      "<channel name=\"c\" type=\"color\" value=\"1 2\"/>"
      "</node></entry></group></node-catalog>",
      "malformed channel rejected");
  rejects(
      "<node-catalog format=\"tetopath-node-catalog\" version=\"1\">"
      "<group id=\"g\"><entry id=\"e\" label=\"E\">"
      "<bogus/></entry></group></node-catalog>",
      "unknown element rejected");
  rejects(
      "<node-catalog format=\"tetopath-node-catalog\" version=\"1\">"
      "<group id=\"g\"><entry id=\"e\" label=\"E\"/></group></node-catalog>",
      "enabled entry without a node or command rejected");

  // The committed catalog is the menu the app actually shows. Loading it here
  // turns a hand-edit mistake into a test failure instead of a warning at
  // runtime.
  const char* candidates[] = {
      "library/nodes/teto_node_catalog.xml",
      "../library/nodes/teto_node_catalog.xml",
      "../../library/nodes/teto_node_catalog.xml",
  };
  NodeCatalog shipped;
  bool loaded = false;
  for (const char* path : candidates) {
    std::string why;
    if (load_node_catalog_file(path, &shipped, &why)) {
      loaded = true;
      break;
    }
  }
  ok(loaded, "committed catalog loads");
  ok(shipped.entry_count() >= 60, "committed catalog is populated");
  ok(shipped.find("chain-metal-noise") != nullptr, "metal chain ships");
  ok(shipped.find("chain-scratched-material") != nullptr,
     "scratches chain ships");
  ok(shipped.find("chain-height-displacement") != nullptr,
     "displacement chain ships");
  ok(shipped.find("chain-rounded-edges") != nullptr, "round-edges chain ships");
  ok(shipped.find("material-override") != nullptr, "override node ships");
  ok(shipped.find("chain-material-override") != nullptr,
     "base + override chain ships");
  ok(shipped.find("mesh-obj") != nullptr, "mesh IO entry ships");
  ok(shipped.find("procedural-box-noise-3d") != nullptr, "fitted Procedural noise ships");

  std::printf("node_catalog_smoke: %d checks\n", checks);
  return 0;
}
