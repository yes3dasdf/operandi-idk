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
//! - the Add Node catalog (`library/nodes/teto_node_catalog.xml`), which
//!   is authoring data rather than a graph yet.
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::collections::{BTreeMap, HashMap, HashSet};
use std::path::{Path, PathBuf};

use super::node_graph::{GraphLink, GraphMaterial, GraphNode, SocketRef, StoredGraph};

/// A sanity budget for one graph, like the node graph's own.
pub const MAX_ITEMS: usize = 4096;
/// A sanity budget for one graph's links.
pub const MAX_LINKS: usize = 65_536;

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
            exposed: Vec::new(),
            groups_used: Vec::new(),
            extra: BTreeMap::new(),
        }
    }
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
