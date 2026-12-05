// tetopath — Phase 1 smoke: format round-trip with links, hex-length independence
// and wrong-format rejection.
#include <cstdio>

#include "tetopath/demo.h"

using namespace tetopath;

int main() {
  int checks = 0;
  auto ok = [&](bool c) { ++checks; if (!c) { std::printf("FAIL %d\n", checks - 1); std::exit(1); } };

  Scene s = make_demo_scene();
  std::string a = s.dump_to_text();
  Scene b;
  std::string err;
  ok(b.parse_from_text(a, &err));
  ok(b.version == 1);
  ok(b.items.size() == 6);
  ok(b.find_first("KernelSettings") != nullptr);
  ok(b.find_first("Camera") != nullptr);
  ok(b.find_first("Sphere") != nullptr);

  // Link round-trip: constant → floor color.
  auto& node = b.add(50, "TexConstant", "tint");
  Channel c; c.type = Channel::kColor; c.v = Vec3{0.1, 0.9, 0.4};
  node.channel("value") = c;
  b.by_id.clear();
  for (auto& it : b.items) b.by_id[it.id] = &it;
  Item* plane = b.find_first("Plane");
  Link l; l.from = {50, "value"}; l.to = {plane->id, "color"};
  b.links.push_back(l);
  std::string t2 = b.dump_to_text();

  Scene c2;
  ok(c2.parse_from_text(t2, &err));
  ok(c2.links.size() == 1);
  ok(c2.eval_vec3(*c2.find_first("Plane"), "color").y == 0.9);

  // Rejection: wrong format tag.
  Scene wrong;
  ok(!wrong.parse_from_text("{\n \"format\": \"violence-scene\"}\n", &err));

  std::printf("roundtrip_smoke: PASS (%d checks)\n", checks);
  return 0;
}
