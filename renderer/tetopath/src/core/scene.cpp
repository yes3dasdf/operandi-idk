#include "tetopath/scene.h"
#include <algorithm>

namespace tetopath {

Item& Scene::add(uint64_t id, const std::string& type, const std::string& name) {
  Item it;
  it.id = id;
  it.type = type;
  it.name = name;
  items.push_back(it);
  return items.back();
}

Item* Scene::get(uint64_t id) {
  auto it = by_id.find(id);
  return it == by_id.end() ? nullptr : it->second;
}

const Item* Scene::get(uint64_t id) const {
  auto it = by_id.find(id);
  return it == by_id.end() ? nullptr : it->second;
}

Item* Scene::find_first(const std::string& type) {
  for (auto& it : items) if (it.type == type) return &it;
  return nullptr;
}

const Item* Scene::find_first(const std::string& type) const {
  for (auto& it : items) if (it.type == type) return &it;
  return nullptr;
}

const Link* Scene::link_into(const OutRef& to) const {
  for (auto& l : links) if (l.to.id == to.id && l.to.ch == to.ch) return &l;
  return nullptr;
}

void Scene::rebuild_index() {
  by_id.clear();
  for (auto& it : items) by_id[it.id] = &it;
}

Scene clone_scene(const Scene& scene) {
  Scene out;
  out.version = scene.version;
  out.items = scene.items;
  out.links = scene.links;
  out.outputs = scene.outputs;
  out.rebuild_index();
  return out;
}

bool Scene::eval_bool(const Item& it, const std::string& ch, bool def) const {
  if (const Link* l = link_into({it.id, ch})) {
    auto f = by_id.find(l->from.id);
    if (f != by_id.end() && f->second) {
      if (const Channel* c = f->second->find(l->from.ch)) {
        if (c->type == Channel::kBool) return c->b;
      }
    }
    return def;
  }
  const Channel* c = it.find(ch);
  return c && c->type == Channel::kBool ? c->b : def;
}

long long Scene::eval_int(const Item& it, const std::string& ch, long long def) const {
  if (const Link* l = link_into({it.id, ch})) {
    auto f = by_id.find(l->from.id);
    if (f != by_id.end() && f->second) {
      if (const Channel* c = f->second->find(l->from.ch)) {
        if (c->type == Channel::kInt) return c->i;
        if (c->type == Channel::kFloat) return (long long)c->f;
      }
    }
    return def;
  }
  const Channel* c = it.find(ch);
  if (!c) return def;
  if (c->type == Channel::kInt) return c->i;
  if (c->type == Channel::kFloat) return (long long)c->f;
  return def;
}

double Scene::eval_float(const Item& it, const std::string& ch, double def) const {
  if (const Link* l = link_into({it.id, ch})) {
    auto f = by_id.find(l->from.id);
    if (f != by_id.end() && f->second) {
      // A deterministic node: each family supplies its own output value.
      if (l->from.ch == "output" && f->second->type == "TexConstant") {
        const Channel* cv = f->second->find("value");
        if (cv && cv->type == Channel::kFloat) return cv->f;
      }
      if (const Channel* c = f->second->find(l->from.ch)) {
        if (c->type == Channel::kFloat || c->type == Channel::kPercent || c->type == Channel::kInt)
          return c->type == Channel::kInt ? double(c->i) : c->f;
      }
    }
    return def;
  }
  const Channel* c = it.find(ch);
  if (!c) return def;
  if (c->type == Channel::kFloat || c->type == Channel::kPercent) return c->f;
  if (c->type == Channel::kInt) return double(c->i);
  return def;
}

std::string Scene::eval_string(const Item& it, const std::string& ch, const std::string& def) const {
  if (const Link* l = link_into({it.id, ch})) {
    auto f = by_id.find(l->from.id);
    if (f != by_id.end() && f->second) {
      if (const Channel* c = f->second->find(l->from.ch)) {
        if (c->type == Channel::kString) return c->s;
      }
    }
    return def;  // broken link = honest fallback (invalid-link report lands later)
  }
  const Channel* c = it.find(ch);
  return c && c->type == Channel::kString ? c->s : def;
}

Vec3 Scene::eval_vec3(const Item& it, const std::string& ch, Vec3 def) const {
  if (const Link* l = link_into({it.id, ch})) {
    auto f = by_id.find(l->from.id);
    if (f != by_id.end() && f->second) {
      if (f->second->type == "TexConstant") {
        const Channel* cv = f->second->find("value");
        if (cv) {
          if (cv->type == Channel::kColor || cv->type == Channel::kVec3) return cv->v;
          if (cv->type == Channel::kFloat || cv->type == Channel::kPercent)
            return {cv->f, cv->f, cv->f};
          if (cv->type == Channel::kInt) return {double(cv->i), double(cv->i), double(cv->i)};
        }
      }
    }
    return def;
  }
  const Channel* c = it.find(ch);
  return c && (c->type == Channel::kColor || c->type == Channel::kVec3) ? c->v : def;
}

bool Scene::parse_from_text(const std::string& text, std::string* err) {
  auto root = json::parse(text, err);
  if (!root || root->kind != json::Value::kObject) {
    if (err && err->empty()) *err = "not a JSON object";
    return false;
  }
  if (root->s("format") != "tetopath-scene") {
    if (err) *err = "wrong format tag";
    return false;
  }
  version = int(root->d("version"));
  if (version < 1) {
    if (err) *err = "invalid scene version " + std::to_string(version);
    return false;
  }
  if (version > Scene::kFormatVersion) {
    if (err) {
      *err = "scene version " + std::to_string(version) +
             " is newer than this reader (" +
             std::to_string(Scene::kFormatVersion) + ")";
    }
    return false;
  }
  if (auto itemsv = root->at("items"); itemsv && itemsv->kind == json::Value::kArray) {
    for (auto& ev : itemsv->arr) {
      if (ev->kind != json::Value::kObject) continue;
      Item it;
      it.id = (uint64_t)ev->d("id");
      it.name = ev->s("name");
      it.type = ev->s("type");
      if (auto chs = ev->at("channels"); chs && chs->kind == json::Value::kObject) {
        for (auto& [k, cv] : chs->obj) {
          Channel c;
          if (cv->has("type") ? cv->at("type")->kind == json::Value::kString : false) c.type = Channel::kNull;
          std::string t = cv->s("type");
          if (t == "bool") { c.type = Channel::kBool; c.b = cv->boolean_of("v"); }
          else if (t == "int") { c.type = Channel::kInt; c.i = (long long)cv->d("v"); }
          else if (t == "float" || t == "percent") { c.type = t == "float" ? Channel::kFloat : Channel::kPercent; c.f = cv->d("v"); }
          else if (t == "string") { c.type = Channel::kString; c.s = cv->s("v"); }
          else if (t == "color" || t == "vec3") {
            c.type = t == "color" ? Channel::kColor : Channel::kVec3;
            if (auto vv = cv->at("v"); vv && vv->kind == json::Value::kArray && vv->arr.size() == 3)
              c.v = {vv->arr[0]->num, vv->arr[1]->num, vv->arr[2]->num};
          }
          it.channels.emplace_back(k, c);
        }
      }
      items.push_back(it);
    }
  }
  if (auto linksv = root->at("links"); linksv && linksv->kind == json::Value::kArray) {
    for (auto& ev : linksv->arr) {
      if (!ev || ev->kind != json::Value::kObject) continue;
      Link l;
      if (auto f = ev->at("from"); f && f->kind == json::Value::kObject) {
        l.from.id = (uint64_t)f->d("node");
        l.from.ch = f->s("channel");
      }
      if (auto t = ev->at("to"); t && t->kind == json::Value::kObject) {
        l.to.id = (uint64_t)t->d("item");
        l.to.ch = t->s("channel");
      }
      links.push_back(l);
    }
  }
  if (auto outsv = root->at("outputs"); outsv && outsv->kind == json::Value::kArray) {
    for (auto& ev : outsv->arr) {
      if (!ev || ev->kind != json::Value::kObject) continue;
      Output out;
      out.name = ev->s("name");
      out.file_path = ev->s("filePath");
      if (auto ps = ev->at("passes"); ps && ps->kind == json::Value::kArray) {
        for (auto& pv : ps->arr) {
          if (!pv || pv->kind != json::Value::kObject) continue;
          OutputPass p;
          p.channel = pv->s("channel");
          p.file_path = pv->s("filePath");
          p.samples = int(pv->d("samples"));
          out.passes.push_back(p);
        }
      }
      outputs.push_back(out);
    }
  }
  by_id.clear();
  for (auto& it : items) by_id[it.id] = &it;
  if (version < Scene::kLayerFormatVersion) {
    for (const Item& item : items) {
      if (item.type == "ShaderTreeRoot" || item.type == "ShaderTreeGroup" ||
          item.type == "ShaderTreeLayer") {
        if (err) {
          *err = "scene version " + std::to_string(version) +
                 " cannot contain layer item '" + item.name +
                 "'; this is a version-2 feature";
        }
        return false;
      }
    }
  }
  if (version < Scene::kVolumeFormatVersion) {
    for (const Item& item : items) {
      if (item.type == "Volume") {
        if (err) {
          *err = "scene version " + std::to_string(version) +
                 " cannot contain volume item '" + item.name +
                 "'; this is a version-3 feature";
        }
        return false;
      }
    }
  }
  return true;
}

std::string Scene::dump_to_text() const {
  json::Value root;
  root.kind = json::Value::kObject;
  auto kv = [&root](std::string k, json::ValuePtr v) { root.obj.emplace_back(k, v); };
  auto number = [](double d) {
    auto v = std::make_shared<json::Value>();
    v->kind = json::Value::kNumber;
    v->num = d;
    return v;
  };
  auto string = [](std::string t) {
    auto v = std::make_shared<json::Value>();
    v->kind = json::Value::kString;
    v->str = t;
    return v;
  };
  kv("format", string("tetopath-scene"));
  int written_version = version;
  if (written_version < Scene::kLayerFormatVersion) {
    for (const Item& item : items) {
      if (item.type == "ShaderTreeRoot" || item.type == "ShaderTreeGroup" ||
          item.type == "ShaderTreeLayer") {
        written_version = Scene::kLayerFormatVersion;
        break;
      }
    }
  }
  // The volume bump is conditional too: a scene without a volume keeps the
  // lowest version it needs, so v1/v2 documents round-trip byte-identically.
  if (written_version < Scene::kVolumeFormatVersion) {
    for (const Item& item : items) {
      if (item.type == "Volume") {
        written_version = Scene::kVolumeFormatVersion;
        break;
      }
    }
  }
  kv("version", number(double(written_version)));

  auto type_name = [](Channel::Type t) {
    switch (t) {
      case Channel::kBool: return "bool";
      case Channel::kInt: return "int";
      case Channel::kFloat: return "float";
      case Channel::kPercent: return "percent";
      case Channel::kString: return "string";
      case Channel::kColor: return "color";
      case Channel::kVec3: return "vec3";
      case Channel::kNull: return "null";
    }
    return "null";
  };

  json::ValuePtr itemsv = std::make_shared<json::Value>();
  itemsv->kind = json::Value::kArray;
  for (auto& it : items) {
    auto iv = std::make_shared<json::Value>();
    iv->kind = json::Value::kObject;
    iv->obj.emplace_back("id", number(double(it.id)));
    iv->obj.emplace_back("name", string(it.name));
    iv->obj.emplace_back("type", string(it.type));
    auto chs = std::make_shared<json::Value>();
    chs->kind = json::Value::kObject;
    for (auto& [k, c] : it.channels) {
      auto cv = std::make_shared<json::Value>();
      cv->kind = json::Value::kObject;
      cv->obj.emplace_back("type", string(type_name(c.type)));
      if (c.type == Channel::kBool) {
        auto b = std::make_shared<json::Value>();
        b->kind = json::Value::kBool;
        b->b = c.b;
        cv->obj.emplace_back("v", b);
      } else if (c.type == Channel::kString) {
        cv->obj.emplace_back("v", string(c.s));
      } else if (c.type == Channel::kColor || c.type == Channel::kVec3) {
        auto vv = std::make_shared<json::Value>();
        vv->kind = json::Value::kArray;
        vv->arr = {number(c.v.x), number(c.v.y), number(c.v.z)};
        cv->obj.emplace_back("v", vv);
      } else if (c.type != Channel::kNull) {
        cv->obj.emplace_back("v", number(c.type == Channel::kInt ? double(c.i) : c.f));
      }
      chs->obj.emplace_back(k, cv);
    }
    iv->obj.emplace_back("channels", chs);
    itemsv->arr.push_back(iv);
  }
  kv("items", itemsv);

  json::ValuePtr linksv = std::make_shared<json::Value>();
  linksv->kind = json::Value::kArray;
  for (auto& l : links) {
    auto lv = std::make_shared<json::Value>();
    lv->kind = json::Value::kObject;
    auto from = std::make_shared<json::Value>();
    from->kind = json::Value::kObject;
    from->obj.emplace_back("node", number(double(l.from.id)));
    from->obj.emplace_back("channel", string(l.from.ch));
    auto to = std::make_shared<json::Value>();
    to->kind = json::Value::kObject;
    to->obj.emplace_back("item", number(double(l.to.id)));
    to->obj.emplace_back("channel", string(l.to.ch));
    lv->obj.emplace_back("from", from);
    lv->obj.emplace_back("to", to);
    linksv->arr.push_back(lv);
  }
  kv("links", linksv);

  if (!outputs.empty()) {
    json::ValuePtr outsv = std::make_shared<json::Value>();
    outsv->kind = json::Value::kArray;
    for (auto& out : outputs) {
      auto ov = std::make_shared<json::Value>();
      ov->kind = json::Value::kObject;
      if (!out.name.empty()) ov->obj.emplace_back("name", string(out.name));
      if (!out.file_path.empty())
        ov->obj.emplace_back("filePath", string(out.file_path));
      if (!out.passes.empty()) {
        auto psv = std::make_shared<json::Value>();
        psv->kind = json::Value::kArray;
        for (auto& p : out.passes) {
          auto pv = std::make_shared<json::Value>();
          pv->kind = json::Value::kObject;
          pv->obj.emplace_back("channel", string(p.channel));
          if (!p.file_path.empty())
            pv->obj.emplace_back("filePath", string(p.file_path));
          if (p.samples != 0) pv->obj.emplace_back("samples", number(p.samples));
          psv->arr.push_back(pv);
        }
        ov->obj.emplace_back("passes", psv);
      }
      outsv->arr.push_back(ov);
    }
    kv("outputs", outsv);
  }

  return json::dump(root);
}

}  // namespace tetopath
