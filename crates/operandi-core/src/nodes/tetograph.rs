//! tetopath scene graphs in Operandi scenes (tetopath node workflow).
//!
//! tetopath's document is one graph store: items are nodes, channels are
//! pins and `links` wire an `output` into a consumer channel
//! (`renderer/tetopath/docs/design/00-format.md` §3 rule 9). This module
//! keeps one of those graphs inside an Operandi scene, so a Node Material
//! can be a tetopath-native material graph instead of a translated
//! MaterialX/Cycles graph.
//!
//! The shape is deliberately the `.mrx` scene shape, not a new one: an
//! Operandi scene stores the same `items` and `links` a tetopath scene
//! has, so a graph can be lifted out of a `.mrx` file, kept in an
//! `.opscene`, and written back into a render packet unchanged.
//!
//! Graphs come from three places:
//!
//! - a tetopath `.mrx` scene: one graph per `Material` item, holding the
//!   items that feed it;
//! - a tetopath material library (`tetopath-material-library` JSON, the
//!   catalog `library/` ships and `File > Import Shader Library...` makes
//!   from `.orbx`/`.mtlx`);
//! - the Add Node catalog (`library/nodes/teto_node_catalog.xml`),
//!   mirrored for the Node View's menus in [`super::tetograph_catalog`]:
//!   its shader entries instantiate as graphs or additions here.
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::collections::{BTreeMap, HashMap, HashSet};
use std::path::{Path, PathBuf};

use super::node_graph::{
    Exposed, GraphLink, GraphMaterial, GraphNode, SocketRef, SocketType, StoredGraph,
};

/// A sanity budget for one graph, like the node graph's own.
pub const MAX_ITEMS: usize = 4096;
/// A sanity budget for one graph's links.
pub const MAX_LINKS: usize = 65_536;

/// One edit to a tetopath graph (the Node View's teto editor): channel
/// values, items and wires. Applied by [`Tetograph::apply_edit`], which
/// validates the result; the editor records it as one undo step.
#[derive(Clone, Debug, PartialEq)]
pub enum TetographEdit {
    /// Set (or add) one channel's typed value on one item.
    SetChannel {
        item: u64,
        channel: String,
        value: TetographChannel,
    },
    /// Add an item (its id must be fresh).
    AddItem { item: TetographItem },
    /// Add several items and their links in one step (a catalog chain).
    AddItems {
        items: Vec<TetographItem>,
        links: Vec<TetographLink>,
    },
    /// Remove an item and every link touching it. The root Material
    /// cannot be removed.
    RemoveItem { item: u64 },
    /// Wire `from`'s output into `to`'s channel (tetopath's
    /// linked-wins: the linked value replaces the channel's own).
    Connect { link: TetographLink },
    /// Remove one wire.
    Disconnect { link: TetographLink },
}

/// One tetopath graph, in the `.mrx` scene shape.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Tetograph {
    /// The `Material` item the graph's shapes resolve by name. It must be
    /// one of `items` and have `type == "Material"`.
    pub root: u64,
    #[serde(default)]
    pub items: Vec<TetographItem>,
    #[serde(default)]
    pub links: Vec<TetographLink>,
}

/// One item (node) in a tetopath graph.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct TetographItem {
    pub id: u64,
    pub name: String,
    #[serde(rename = "type")]
    pub kind: String,
    #[serde(default, skip_serializing_if = "BTreeMap::is_empty")]
    pub channels: BTreeMap<String, TetographChannel>,
}

/// One typed channel (pin) on a tetopath item.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct TetographChannel {
    #[serde(rename = "type")]
    pub kind: String,
    #[serde(rename = "v")]
    pub value: Value,
}

/// One link: `from` names the producing node, `to` the consuming item.
/// The field names follow tetopath's `.mrx` shape, where the two ends use
/// different spellings.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct TetographLink {
    pub from: TetographRef,
    pub to: TetographRef,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct TetographRef {
    #[serde(default, skip_serializing_if = "is_zero")]
    pub node: u64,
    #[serde(default, skip_serializing_if = "is_zero")]
    pub item: u64,
    pub channel: String,
}

fn is_zero(v: &u64) -> bool {
    *v == 0
}

impl TetographRef {
    /// The item id either spelling names.
    pub fn id(&self) -> u64 {
        if self.node != 0 { self.node } else { self.item }
    }
}

impl Tetograph {
    /// Every picture path a `TexImage` item reads, in item order.
    pub fn image_paths(&self) -> impl Iterator<Item = &str> {
        self.items.iter().filter_map(|item| {
            let channel = item.channels.get("file")?;
            (channel.kind == "string")
                .then(|| channel.value.as_str())
                .flatten()
        })
    }

    /// [`Self::image_paths`] for rewriting; the same channels, mutable.
    pub fn image_paths_mut(&mut self) -> impl Iterator<Item = &mut String> {
        self.items.iter_mut().filter_map(|item| {
            let channel = item.channels.get_mut("file")?;
            if channel.kind != "string" {
                return None;
            }
            match &mut channel.value {
                Value::String(path) => Some(path),
                _ => None,
            }
        })
    }

    /// Rewrites the picture channels the app copied into the project
    /// (`old` path → `new`), so a saved scene reads them from the project.
    pub fn repath_images(&mut self, moved: &HashMap<PathBuf, PathBuf>) {
        if moved.is_empty() {
            return;
        }
        for path in self.image_paths_mut() {
            if let Some(new) = moved.get(Path::new(path.as_str())) {
                *path = new.to_string_lossy().into_owned();
            }
        }
    }

    /// The root `Material` item.
    pub fn root(&self) -> Option<&TetographItem> {
        self.items
            .iter()
            .find(|i| i.id == self.root && i.kind == "Material")
    }

    /// The graph's display name: the root Material's name.
    pub fn name(&self) -> String {
        self.root()
            .map(|i| i.name.clone())
            .unwrap_or_else(|| "Tetopath Graph".into())
    }

    /// Checks identities, channel types and link endpoints. A graph that
    /// passes this can be written into a packet without surprises.
    pub fn validate(&self) -> crate::Result<()> {
        if self.items.is_empty() {
            return Err("The tetopath graph has no items".into());
        }
        if self.items.len() > MAX_ITEMS {
            return Err(format!(
                "The tetopath graph has {} items; the limit is {MAX_ITEMS}",
                self.items.len()
            ));
        }
        if self.links.len() > MAX_LINKS {
            return Err(format!(
                "The tetopath graph has {} links; the limit is {MAX_LINKS}",
                self.links.len()
            ));
        }
        let mut ids = HashSet::new();
        for item in &self.items {
            if item.id == 0 || !ids.insert(item.id) {
                return Err("The tetopath graph has an invalid or repeated item id".into());
            }
            if item.kind.trim().is_empty() {
                return Err(format!("{}: the tetopath item has no type", item.name));
            }
            for (name, channel) in &item.channels {
                if name.trim().is_empty() {
                    return Err(format!("{}: a tetopath channel has no name", item.name));
                }
                check_channel(item, name, channel)?;
            }
        }
        if self.root().is_none() {
            return Err("The tetopath graph's root is not a Material item".into());
        }
        for link in &self.links {
            let from = link.from.id();
            let to = link.to.id();
            if from == 0 || !ids.contains(&from) {
                return Err("The tetopath graph links from a missing item".into());
            }
            if to == 0 || !ids.contains(&to) {
                return Err("The tetopath graph links into a missing item".into());
            }
            if link.from.channel.trim().is_empty() || link.to.channel.trim().is_empty() {
                return Err("The tetopath graph has a link with no channel".into());
            }
        }
        Ok(())
    }

    /// A read-only node view of the graph for the Node View panel: one box
    /// per item, one wire per link. Layout is left to the panel.
    pub fn view(&self) -> GraphMaterial {
        let names: HashMap<u64, &str> =
            self.items.iter().map(|i| (i.id, i.name.as_str())).collect();
        GraphMaterial {
            name: self.name(),
            output: self.root().map(|i| i.name.clone()).unwrap_or_default(),
            nodes: self
                .items
                .iter()
                .map(|i| {
                    let mut props = BTreeMap::new();
                    for (name, channel) in &i.channels {
                        props.insert(name.clone(), Value::String(channel_text(channel)));
                    }
                    GraphNode {
                        name: i.name.clone(),
                        idname: format!("Tetopath {}", i.kind),
                        props,
                        image: None,
                        inputs: BTreeMap::new(),
                        extra: BTreeMap::new(),
                    }
                })
                .collect(),
            links: self
                .links
                .iter()
                .filter_map(|l| {
                    let from = names.get(&l.from.id())?;
                    let to = names.get(&l.to.id())?;
                    Some(GraphLink {
                        from: SocketRef::new(from, &l.from.channel),
                        to: SocketRef::new(to, &l.to.channel),
                        extra: BTreeMap::new(),
                    })
                })
                .collect(),
            exposed: self.exposed(),
            groups_used: Vec::new(),
            extra: BTreeMap::new(),
        }
    }
}

impl Tetograph {
    /// The root Material's own channels as exposed inputs: the universal
    /// material's working set (albedo, roughness, specular, ior,
    /// transmission, coat, sheen, emission…), derived from the graph as
    /// imported so older scenes gain them too. A channel with an incoming
    /// link is driven by its node (tetopath's linked-wins), so it is not
    /// exposed; string and bool channels (the model choice, fakeShadows)
    /// have no field in the exposed-input controls and are left out. Each
    /// exposed default is the channel's own value: a layer without its
    /// own value follows the graph.
    pub fn exposed(&self) -> Vec<Exposed> {
        const ORDER: &[&str] = &[
            "albedo",
            "roughness",
            "specular",
            "metallic",
            "ior",
            "transmission",
            "transmissionColor",
            "transmissionDepth",
            "emissionColor",
            "emissionWeight",
            "sheen",
            "sheenColor",
            "sheenRoughness",
            "coat",
            "coatRoughness",
            "coatIor",
            "coatDarkening",
            "bumpHeight",
            "normalScale",
            "coatingBumpHeight",
            "coatingNormalScale",
        ];
        let Some(root) = self.root() else {
            return Vec::new();
        };
        let linked: HashSet<&str> = self
            .links
            .iter()
            .filter(|l| l.to.id() == root.id)
            .map(|l| l.to.channel.as_str())
            .collect();
        let mut names: Vec<&str> = ORDER
            .iter()
            .copied()
            .filter(|n| root.channels.contains_key(*n))
            .collect();
        names.extend(
            root.channels
                .keys()
                .filter(|n| !ORDER.contains(&n.as_str()))
                .map(|s| s.as_str()),
        );
        let mut out = Vec::new();
        for name in names {
            if linked.contains(name) {
                continue;
            }
            let channel = &root.channels[name];
            let kind = match channel.kind.as_str() {
                "color" => SocketType::Rgba,
                "vec3" | "angle3" | "distance3" => SocketType::Vector,
                "float" | "int" | "percent" => SocketType::Value,
                _ => continue,
            };
            let values = super::node_graph::numbers(&channel.value);
            if values.is_empty() {
                continue;
            }
            let (min, max) = match name {
                "roughness" | "specular" | "metallic" | "transmission" | "sheen"
                | "sheenRoughness" | "coat" | "coatRoughness" | "coatDarkening" => {
                    (Some(0.), Some(1.))
                }
                "ior" | "coatIor" => (Some(1.), Some(4.)),
                _ => (None, None),
            };
            out.push(Exposed {
                name: name.to_owned(),
                to: SocketRef::new(&root.name, name),
                kind,
                default: serde_json::json!(values),
                min,
                max,
            });
        }
        out
    }

    /// Write a layer's exposed-input values into the root Material's
    /// channels (the render packet carries the graph as it is, so the
    /// layer's overrides ride along). A linked channel stays driven by
    /// its node; an unknown name is ignored.
    pub fn apply_overrides(&mut self, overrides: &BTreeMap<String, Vec<f64>>) {
        if overrides.is_empty() {
            return;
        }
        let Some(root_id) = self.root().map(|i| i.id) else {
            return;
        };
        let linked: HashSet<&str> = self
            .links
            .iter()
            .filter(|l| l.to.id() == root_id)
            .map(|l| l.to.channel.as_str())
            .collect();
        let Some(root) = self.items.iter_mut().find(|i| i.id == root_id) else {
            return;
        };
        for (name, values) in overrides {
            if values.is_empty() || linked.contains(name.as_str()) {
                continue;
            }
            let Some(channel) = root.channels.get_mut(name) else {
                continue;
            };
            match channel.kind.as_str() {
                "float" | "percent" => channel.value = serde_json::json!(values[0]),
                "int" => channel.value = serde_json::json!(values[0].round() as i64),
                "color" | "vec3" | "angle3" | "distance3" => {
                    channel.value = serde_json::json!(values)
                }
                _ => {}
            }
        }
    }

    /// Apply one editor edit and name it for the undo step. The graph is
    /// validated afterwards; an edit that cannot apply is an error and
    /// leaves the graph untouched at the caller's candidate copy.
    pub fn apply_edit(&mut self, edit: TetographEdit) -> crate::Result<String> {
        let label = match edit {
            TetographEdit::SetChannel {
                item,
                channel,
                value,
            } => {
                let found = self.items.iter_mut().find(|i| i.id == item);
                let Some(item) = found else {
                    return Err(format!("No tetopath item {item}"));
                };
                let name = item.name.clone();
                item.channels.insert(channel.clone(), value);
                format!("Edit {name} {channel}")
            }
            TetographEdit::AddItem { item } => {
                if item.id == 0 || self.items.iter().any(|i| i.id == item.id) {
                    return Err(format!("Tetopath item id {} is taken", item.id));
                }
                let name = item.name.clone();
                self.items.push(item);
                format!("Add {name}")
            }
            TetographEdit::AddItems { items, links } => {
                if items.is_empty() {
                    return Err("Nothing to add".into());
                }
                let name = items.first().map_or_default(|i| i.name.clone());
                for item in &items {
                    if item.id == 0 || self.items.iter().any(|i| i.id == item.id) {
                        return Err(format!("Tetopath item id {} is taken", item.id));
                    }
                }
                self.items.extend(items);
                self.links.extend(links);
                format!("Add {name}")
            }
            TetographEdit::RemoveItem { item } => {
                if item == self.root {
                    return Err("The root Material can't be removed".into());
                }
                let Some(at) = self.items.iter().position(|i| i.id == item) else {
                    return Err(format!("No tetopath item {item}"));
                };
                let name = self.items.remove(at).name;
                self.links
                    .retain(|l| l.from.id() != item && l.to.id() != item);
                format!("Remove {name}")
            }
            TetographEdit::Connect { link } => {
                if !self.items.iter().any(|i| i.id == link.from.id())
                    || !self.items.iter().any(|i| i.id == link.to.id())
                {
                    return Err("A link endpoint is missing".into());
                }
                let to_name = self
                    .items
                    .iter()
                    .find(|i| i.id == link.to.id())
                    .map(|i| i.name.clone())
                    .unwrap_or_default();
                let label = format!("Connect to {to_name} {}", link.to.channel);
                if !self.links.iter().any(|l| {
                    l.from.id() == link.from.id()
                        && l.from.channel == link.from.channel
                        && l.to.id() == link.to.id()
                        && l.to.channel == link.to.channel
                }) {
                    self.links.push(link);
                }
                label
            }
            TetographEdit::Disconnect { link } => {
                self.links.retain(|l| {
                    !(l.from.id() == link.from.id()
                        && l.from.channel == link.from.channel
                        && l.to.id() == link.to.id()
                        && l.to.channel == link.to.channel)
                });
                "Disconnect".into()
            }
        };
        self.validate()?;
        Ok(label)
    }

    /// A fresh item of a catalogued teto kind, with the catalog's default
    /// channels (`library/nodes/teto_node_catalog.xml`): the texture
    /// nodes a Material's channels are fed from. `None` for a kind the
    /// editor does not add.
    pub fn template_item(kind: &str, id: u64, name: String) -> Option<TetographItem> {
        let channel = |name: &str, ty: &str, value: Value| {
            (
                name.to_owned(),
                TetographChannel {
                    kind: ty.to_owned(),
                    value,
                },
            )
        };
        let channels: Vec<(String, TetographChannel)> = match kind {
            "TexConstant" => vec![channel(
                "value",
                "color",
                serde_json::json!([0.8, 0.8, 0.8]),
            )],
            "TexChecker" => vec![
                channel("colorA", "color", serde_json::json!([0.85, 0.85, 0.8])),
                channel("colorB", "color", serde_json::json!([0.12, 0.28, 0.5])),
                channel("scale", "vec3", serde_json::json!([2, 2, 2])),
                channel("projection", "string", serde_json::json!("Object")),
            ],
            "TexNoise" => vec![
                channel("noiseType", "string", serde_json::json!("Value")),
                channel("colorA", "float", serde_json::json!(0.15)),
                channel("colorB", "float", serde_json::json!(0.45)),
                channel("scale", "vec3", serde_json::json!([3, 3, 3])),
                channel("octaves", "int", serde_json::json!(4)),
                channel("lacunarity", "float", serde_json::json!(2)),
                channel("gain", "float", serde_json::json!(0.5)),
                channel("seed", "int", serde_json::json!(7)),
                channel("projection", "string", serde_json::json!("Object")),
            ],
            "TexImage" => vec![
                channel("file", "string", serde_json::json!("")),
                channel("wrap", "string", serde_json::json!("Repeat")),
                channel("colorSpace", "string", serde_json::json!("sRGB")),
                channel("projection", "string", serde_json::json!("UV")),
            ],
            _ => return None,
        };
        Some(TetographItem {
            id,
            name,
            kind: kind.to_owned(),
            channels: channels.into_iter().collect(),
        })
    }

    /// A fresh graph for a catalog entry, for changing a shader to it:
    /// the entry's items and links, rooted at its Material. An entry with
    /// no Material (a texture or auxiliary node) grows the catalog's
    /// Universal Material as its root, so the result always validates.
    /// Item ids start at `first_id`. `None` for a disabled entry.
    pub fn from_catalog(
        entry: &super::tetograph_catalog::CatalogEntry,
        first_id: u64,
    ) -> Option<Tetograph> {
        if !entry.enabled {
            return None;
        }
        let mut taken: HashSet<String> = HashSet::new();
        let (nodes, links): (Vec<super::tetograph_catalog::CatalogNode>, Vec<_>) =
            if entry.nodes.iter().any(|n| n.kind == "Material") {
                (entry.nodes.to_vec(), entry.links.to_vec())
            } else {
                let universal = super::tetograph_catalog::CATALOG
                    .iter()
                    .find(|e| e.id == "spectral-universal")?;
                let mut nodes = universal.nodes.to_vec();
                nodes.extend(entry.nodes.iter().copied());
                (nodes, entry.links.to_vec())
            };
        let (items, links, root) = instantiate(&nodes, &links, first_id, &mut taken);
        let graph = Tetograph { root, items, links };
        graph.validate().ok()?;
        Some(graph)
    }

    /// The items and links a catalog entry adds to this graph (its menu
    /// chain, wired as the catalog wires it), ids from `first_id`, names
    /// uniquified against this graph's. Empty for a disabled entry.
    pub fn catalog_additions(
        &self,
        entry: &super::tetograph_catalog::CatalogEntry,
        first_id: u64,
    ) -> (Vec<TetographItem>, Vec<TetographLink>) {
        if !entry.enabled {
            return (Vec::new(), Vec::new());
        }
        let mut taken: HashSet<String> = self.items.iter().map(|i| i.name.clone()).collect();
        let (items, links, _) = instantiate(entry.nodes, entry.links, first_id, &mut taken);
        (items, links)
    }
}

/// Instantiate catalog nodes with fresh ids (`first_id`, upward), names
/// uniquified against `taken` (which gains each new name), and the
/// entry's links remapped by local id. Returns the root id: the first
/// Material item's, or 0 when the entry has none.
fn instantiate(
    nodes: &[super::tetograph_catalog::CatalogNode],
    links: &[super::tetograph_catalog::CatalogLink],
    first_id: u64,
    taken: &mut HashSet<String>,
) -> (Vec<TetographItem>, Vec<TetographLink>, u64) {
    let mut by_local: HashMap<&str, u64> = HashMap::new();
    let mut items = Vec::with_capacity(nodes.len());
    let mut root = 0;
    for (at, node) in nodes.iter().enumerate() {
        let id = first_id + at as u64;
        by_local.insert(node.local, id);
        if root == 0 && node.kind == "Material" {
            root = id;
        }
        let mut name = node.name.to_owned();
        if taken.contains(&name) {
            for n in 2.. {
                let candidate = format!("{name} {n}");
                if !taken.contains(&candidate) {
                    name = candidate;
                    break;
                }
            }
        }
        taken.insert(name.clone());
        items.push(TetographItem {
            id,
            name,
            kind: node.kind.to_owned(),
            channels: node
                .channels
                .iter()
                .map(|(n, ty, raw)| ((*n).to_owned(), super::tetograph_catalog::channel(ty, raw)))
                .collect(),
        });
    }
    let links = links
        .iter()
        .filter_map(|l| {
            Some(TetographLink {
                from: TetographRef {
                    node: *by_local.get(l.from)?,
                    item: 0,
                    channel: "output".into(),
                },
                to: TetographRef {
                    node: 0,
                    item: *by_local.get(l.to)?,
                    channel: l.to_channel.to_owned(),
                },
            })
        })
        .collect();
    (items, links, root)
}

fn channel_text(c: &TetographChannel) -> String {
    match (&c.kind[..], &c.value) {
        ("color" | "vec3" | "angle3" | "distance3", Value::Array(v)) => v
            .iter()
            .map(|x| {
                x.as_f64()
                    .map_or_else(|| x.to_string(), |n| format!("{n:.3}"))
            })
            .collect::<Vec<_>>()
            .join(", "),
        (_, Value::String(s)) => s.clone(),
        (_, other) => other.to_string(),
    }
}

fn check_channel(
    item: &TetographItem,
    name: &str,
    channel: &TetographChannel,
) -> crate::Result<()> {
    let v = &channel.value;
    let bad = || {
        Err(format!(
            "{}: tetopath channel '{name}' is a {} with the wrong value {v}",
            item.name, channel.kind
        ))
    };
    match channel.kind.as_str() {
        "bool" if v.is_boolean() => Ok(()),
        "int" if v.is_i64() || v.is_u64() => Ok(()),
        "float" | "percent" if v.is_number() => Ok(()),
        "string" | "enum" if v.is_string() => Ok(()),
        "color" | "vec3" | "angle3" | "distance3" => match v {
            Value::Array(a) if a.len() == 3 && a.iter().all(Value::is_number) => Ok(()),
            _ => bad(),
        },
        "bool" | "int" | "float" | "percent" | "string" | "enum" => bad(),
        other => Err(format!(
            "{}: tetopath channel '{name}' has the unknown type '{other}'",
            item.name
        )),
    }
}

/// A tetopath graph file's contents: a `.mrx` scene or a material library.
pub struct ImportedGraphs {
    /// One stored graph per material, ready for the Nodes section.
    pub graphs: Vec<StoredGraph>,
    /// Picture files the graphs read, resolved against the source folder.
    /// The app copies these into the project and rewrites the paths.
    pub images: Vec<PathBuf>,
    /// Materials that could not be read; the others still import.
    pub refused: Vec<String>,
}

/// Whether `text` is a tetopath material library rather than a node graph.
pub fn is_library(text: &str) -> bool {
    matches!(
        serde_json::from_str::<Value>(text),
        Ok(Value::Object(o)) if o.get("format").and_then(Value::as_str) == Some(LIBRARY_FORMAT)
    )
}

/// Whether `text` is a tetopath scene (`.mrx` JSON) rather than a node
/// graph. A scene may be wrapped in the container's `scene.json` only.
pub fn is_scene(text: &str) -> bool {
    matches!(
        serde_json::from_str::<Value>(text),
        Ok(Value::Object(o)) if o.get("items").is_some_and(Value::is_array)
    )
}

/// Imports every material in a `.mrx` scene or a material library. Graph
/// item ids are local to each graph, so they are kept as written.
pub fn import_text(text: &str, folder: Option<&Path>) -> crate::Result<ImportedGraphs> {
    let value: Value =
        serde_json::from_str(text).map_err(|e| format!("Not a tetopath graph file: {e}"))?;
    let mut out = ImportedGraphs {
        graphs: Vec::new(),
        images: Vec::new(),
        refused: Vec::new(),
    };
    let graphs = match value {
        Value::Object(ref o) if o.get("format").and_then(Value::as_str) == Some(LIBRARY_FORMAT) => {
            library_graphs(&value, &mut out.refused)?
        }
        Value::Object(_) => scene_graphs(&value, &mut out.refused)?,
        _ => return Err("Not a tetopath graph file".into()),
    };
    for graph in graphs {
        let name = graph.name();
        if let Err(e) = graph.validate() {
            out.refused.push(format!("{name}: {e}"));
            continue;
        }
        let mut items = graph.items.clone();
        if let Some(folder) = folder {
            resolve_images(&mut items, folder, &mut out.images);
        }
        out.graphs.push(StoredGraph {
            id: 0,
            material: GraphMaterial {
                name,
                output: graph.name(),
                nodes: Vec::new(),
                links: Vec::new(),
                exposed: Vec::new(),
                groups_used: Vec::new(),
                extra: BTreeMap::new(),
            },
            groups: Vec::new(),
            source: Value::Null,
            licence: Value::Null,
            materialx: None,
            tetograph: Some(Tetograph { items, ..graph }),
        });
    }
    if out.graphs.is_empty() {
        let why = if out.refused.is_empty() {
            String::new()
        } else {
            format!(" {}", out.refused.join(" "))
        };
        return Err(format!("Nothing was imported.{why}"));
    }
    out.refused.sort();
    out.refused.dedup();
    Ok(out)
}

/// Picture paths in a graph: a relative path resolves against the source
/// folder, and the graph keeps the resolved path so the packet finds it.
fn resolve_images(items: &mut [TetographItem], folder: &Path, images: &mut Vec<PathBuf>) {
    for item in items {
        let Some(channel) = item.channels.get_mut("file") else {
            continue;
        };
        if channel.kind != "string" {
            continue;
        }
        let Some(path) = channel.value.as_str() else {
            continue;
        };
        if path.is_empty() {
            continue;
        }
        let path = Path::new(path);
        let resolved = if path.is_absolute() {
            path.to_path_buf()
        } else {
            folder.join(path)
        };
        if resolved.is_file() {
            if !images.iter().any(|p| p == &resolved) {
                images.push(resolved.clone());
            }
            channel.value = Value::String(resolved.to_string_lossy().into_owned());
        }
    }
}

fn scene_graphs(value: &Value, refused: &mut Vec<String>) -> crate::Result<Vec<Tetograph>> {
    let items: Vec<TetographItem> = serde_json::from_value(
        value
            .get("items")
            .cloned()
            .ok_or("Not a tetopath scene: no items")?,
    )
    .map_err(|e| format!("Not a tetopath scene: {e}"))?;
    let links: Vec<TetographLink> = serde_json::from_value(
        value
            .get("links")
            .cloned()
            .unwrap_or_else(|| Value::Array(Vec::new())),
    )
    .map_err(|e| format!("Not a tetopath scene: {e}"))?;
    let roots: Vec<&TetographItem> = items.iter().filter(|i| i.kind == "Material").collect();
    if roots.is_empty() {
        return Err("The tetopath scene has no Material item".into());
    }
    let mut out = Vec::new();
    for root in roots {
        // Only the items that feed this material: a scene may hold a
        // camera, lights and several materials.
        let mut keep: HashSet<u64> = HashSet::new();
        let mut stack = vec![root.id];
        while let Some(id) = stack.pop() {
            if !keep.insert(id) {
                continue;
            }
            for link in &links {
                if link.to.id() == id {
                    stack.push(link.from.id());
                }
            }
        }
        let graph = Tetograph {
            root: root.id,
            items: items
                .iter()
                .filter(|i| keep.contains(&i.id))
                .cloned()
                .collect(),
            links: links
                .iter()
                .filter(|l| keep.contains(&l.from.id()) && keep.contains(&l.to.id()))
                .cloned()
                .collect(),
        };
        if let Err(e) = graph.validate() {
            refused.push(format!("{}: {e}", root.name));
        } else {
            out.push(graph);
        }
    }
    Ok(out)
}

/// tetopath's material-library format (`docs/design/26-material-library.md`).
pub const LIBRARY_FORMAT: &str = "tetopath-material-library";
/// The library version this build reads.
pub const LIBRARY_VERSION: u32 = 1;

#[derive(Deserialize)]
struct LibraryFile {
    format: String,
    version: u32,
    #[serde(default)]
    entries: Vec<LibraryEntry>,
}

#[derive(Deserialize)]
struct LibraryEntry {
    id: String,
    name: String,
    root: u64,
    #[serde(default)]
    items: Vec<TetographItem>,
    #[serde(default)]
    links: Vec<TetographLink>,
    #[serde(default)]
    icon: Option<String>,
}

fn library_graphs(value: &Value, refused: &mut Vec<String>) -> crate::Result<Vec<Tetograph>> {
    let file: LibraryFile = serde_json::from_value(value.clone())
        .map_err(|e| format!("Not a tetopath material library: {e}"))?;
    if file.format != LIBRARY_FORMAT {
        return Err(format!(
            "Not a tetopath material library (format \"{}\")",
            file.format
        ));
    }
    if file.version == 0 || file.version > LIBRARY_VERSION {
        return Err(format!(
            "The tetopath material library uses version {}; this build reads up to {LIBRARY_VERSION}",
            file.version
        ));
    }
    if file.entries.is_empty() {
        return Err("The tetopath material library holds no materials".into());
    }
    let mut seen = HashSet::new();
    let mut out = Vec::new();
    for entry in file.entries {
        if entry.id.trim().is_empty() || !seen.insert(entry.id.clone()) {
            refused.push("A material library entry has no id or repeats one".into());
            continue;
        }
        let graph = Tetograph {
            root: entry.root,
            items: entry.items,
            links: entry.links,
        };
        if let Err(e) = graph.validate() {
            refused.push(format!("{}: {e}", entry.name));
            continue;
        }
        let _ = entry.icon;
        out.push(Tetograph {
            items: graph.items,
            links: graph.links,
            root: graph.root,
        });
    }
    Ok(out)
}

#[cfg(test)]
#[path = "tetograph_tests.rs"]
mod tests;
