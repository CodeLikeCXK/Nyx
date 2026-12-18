#!/usr/bin/env python3
"""Bidirectional UML <-> Code derivation and invariant verification tool for Nyx Toaster.

Zero external dependencies (Python 3.12 standard library only).

Subcommands:
  render   Generate color-coded Mermaid UML documentation from the canonical JSON spec.
  derive   Generate C++20 stubs for new/interface nodes and file:line modification guides.
  extract  Reverse-extract classes, namespaces, includes, shader features, and deps from C++/Slang.
  verify   Cross-check the canonical UML spec and invariants against extracted code.
  workflow Execute render -> extract -> verify -> derive (dry-run P0) in one pass.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from dataclasses import dataclass, field
from datetime import datetime
from pathlib import Path
from typing import Any

PHASE_ORDER = {
    "baseline": 0,
    "P0": 1,
    "P1": 2,
    "P2": 3,
    "P3": 4,
    "all": 5,
}

CODE_EXTENSIONS = {".h", ".hpp", ".inl", ".cpp", ".c", ".slang", ".hlsl", ".hlsli"}
SHADER_EXTENSIONS = {".slang", ".hlsl", ".hlsli"}
SCAN_ROOTS = [
    "MiniEngine/Core",
    "MiniEngine/Model",
    "MiniEngine/SceneViewer",
    "MiniEngine/BakerCLI",
    "MiniEngine/Tests",
    "MiniEngine/Tools/MitsubaValidation",
]


def normalize_rel(path: Path, repo_root: Path) -> str:
    """Return POSIX-style relative path from repo_root."""
    return path.resolve().relative_to(repo_root.resolve()).as_posix()


def file_uri(repo_root: Path, rel_path: str, line: int | None = None) -> str:
    """Build a clickable file:/// URI with forward slashes."""
    abs_posix = (repo_root / rel_path).resolve().as_posix()
    if line is not None:
        return f"file:///{abs_posix}#L{line}"
    return f"file:///{abs_posix}"


def strip_cpp_comments_preserve_lines(text: str) -> str:
    """Strip C/C++/Slang // and /* */ comments while preserving exact line numbers."""
    out: list[str] = []
    n = len(text)
    i = 0
    in_string = False
    in_char = False

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""

        if in_string:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(nxt)
                i += 2
                continue
            if ch == '"':
                in_string = False
            i += 1
            continue

        if in_char:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(nxt)
                i += 2
                continue
            if ch == "'":
                in_char = False
            i += 1
            continue

        if ch == '"':
            in_string = True
            out.append(ch)
            i += 1
            continue
        if ch == "'":
            in_char = True
            out.append(ch)
            i += 1
            continue

        if ch == "/" and nxt == "/":
            i += 2
            while i < n and text[i] != "\n":
                out.append(" ")
                i += 1
            continue

        if ch == "/" and nxt == "*":
            out.append("  ")
            i += 2
            while i < n:
                if text[i] == "*" and i + 1 < n and text[i + 1] == "/":
                    out.append("  ")
                    i += 2
                    break
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
            continue

        out.append(ch)
        i += 1

    return "".join(out)


def strip_xml_comments_preserve_lines(text: str) -> str:
    """Strip <!-- ... --> XML comments while preserving line numbers."""
    def _repl(match: re.Match[str]) -> str:
        return "".join("\n" if c == "\n" else " " for c in match.group(0))

    return re.sub(r"<!--.*?-->", _repl, text, flags=re.DOTALL)


def read_text_safe(path: Path) -> str:
    """Read text file safely across mixed encodings."""
    return path.read_text(encoding="utf-8", errors="replace")


def find_pattern_lines(clean_text: str, pattern: str) -> list[tuple[int, str]]:
    """Return [(1-based line, trimmed line text)] matching regex pattern in clean_text."""
    regex = re.compile(pattern)
    hits: list[tuple[int, str]] = []
    for idx, line in enumerate(clean_text.splitlines(), start=1):
        if regex.search(line):
            hits.append((idx, line.strip()))
    return hits


def sanitize_mermaid_member(member: str) -> str:
    """Format member strings safely for Mermaid classDiagram."""
    return member.replace("<", "~").replace(">", "~")


def render_uml_markdown(spec: dict[str, Any], repo_root: Path) -> str:
    """Render color-coded target UML Mermaid diagram and specification tables."""
    meta = spec["metadata"]
    legend = meta["color_legend"]
    layers = spec["layers"]
    nodes = spec["nodes"]
    edges = spec["edges"]
    node_map = {n["id"]: n for n in nodes}

    lines: list[str] = []
    lines.append(f"# {meta['name']}")
    lines.append("")
    lines.append(f"> **Version**: `{meta['version']}` · **Engine**: {meta['engine']} · **Spec**: [toaster_architecture_spec.json]({file_uri(repo_root, 'docs/toaster_architecture_spec.json')})")
    lines.append("")
    lines.append("## 1. Color & Marker Legend")
    lines.append("")
    lines.append("| Marker | Status | Visual Color | Meaning |")
    lines.append("| :--- | :--- | :--- | :--- |")
    for status_key in ["new", "interface", "modified", "retained", "removed"]:
        item = legend[status_key]
        marker = f"<<{item['stereotype']}>>" if status_key == "retained" else f"<<{item['stereotype']} - Px>>"
        lines.append(
            f"| `{marker}` | `{status_key}` | `{item['classDef'].split(',')[0].replace('fill:', '')}` | {item['meaning']} |"
        )
    lines.append("")
    lines.append("## 2. Target Architecture UML Diagram")
    lines.append("")
    lines.append("```mermaid")
    lines.append("classDiagram")
    lines.append("    direction TB")
    lines.append("")

    nodes_by_layer: dict[str, list[dict[str, Any]]] = {layer["id"]: [] for layer in layers}
    for node in nodes:
        nodes_by_layer.setdefault(node["layer"], []).append(node)

    for layer in layers:
        layer_id = layer["id"]
        lines.append(f"    namespace {layer_id} {{")
        for node in nodes_by_layer.get(layer_id, []):
            nid = node["id"]
            st = node["status"]
            stereo = legend[st]["stereotype"]
            phase = node["phase"]
            tag = f"<<{stereo}>>" if st == "retained" else f"<<{stereo} - {phase}>>"
            lines.append(f"        class {nid} {{")
            lines.append(f"            {tag}")
            for fld in node.get("fields", []):
                lines.append(f"            {sanitize_mermaid_member(fld)}")
            for mth in node.get("methods", []):
                lines.append(f"            {sanitize_mermaid_member(mth)}")
            lines.append("        }")
        lines.append("    }")
        lines.append("")

    lines.append("    %% Inheritance / Interface Realizations")
    for node in nodes:
        for base_id in node.get("inherits", []):
            base_node = node_map.get(base_id)
            arrow = "<|.." if base_node and base_node["kind"] == "interface" else "<|--"
            lines.append(f"    {base_id} {arrow} {node['id']}")

    lines.append("")
    lines.append("    %% Composition, Usage & Production")
    for edge in edges:
        etype = edge["type"]
        if etype == "forbids":
            continue
        arrow = "*--" if etype == "composes" else ("..>" if etype == "produces" else "-->")
        label = edge.get("label", "").strip()
        if label:
            lines.append(f"    {edge['from']} {arrow} {edge['to']} : {label}")
        else:
            lines.append(f"    {edge['from']} {arrow} {edge['to']}")

    lines.append("")
    lines.append("    %% Color Classes")
    lines.append(f"    classDef newClass {legend['new']['classDef']}")
    lines.append(f"    classDef ifaceClass {legend['interface']['classDef']}")
    lines.append(f"    classDef modClass {legend['modified']['classDef']}")
    lines.append(f"    classDef retClass {legend['retained']['classDef']}")
    lines.append(f"    classDef remClass {legend['removed']['classDef']}")

    style_map = {
        "new": "newClass",
        "interface": "ifaceClass",
        "modified": "modClass",
        "retained": "retClass",
        "removed": "remClass",
    }
    for node in nodes:
        lines.append(f"    class {node['id']} {style_map[node['status']]}")
    lines.append("```")
    lines.append("")

    lines.append("## 3. Forbidden Architectural Boundaries (Enforced by `verify`)")
    lines.append("")
    lines.append("| Source | Forbidden Target | Rule / Rationale |")
    lines.append("| :--- | :--- | :--- |")
    for edge in edges:
        if edge["type"] == "forbids":
            lines.append(f"| `{edge['from']}` | `{edge['to']}` | {edge['label']} |")
    lines.append("")

    lines.append("## 4. Phased Implementation Manifest (P0 -> P3)")
    lines.append("")
    for phase in ["P0", "P1", "P2", "P3"]:
        phase_nodes = [n for n in nodes if n["phase"] == phase and n["status"] != "retained"]
        lines.append(f"### Phase {phase}")
        lines.append("")
        lines.append("| Node | Status | Target Files | Key Notes |")
        lines.append("| :--- | :--- | :--- | :--- |")
        for n in phase_nodes:
            files_str = ", ".join(f"`{f}`" for f in n["files"])
            lines.append(f"| `{n['id']}` | `{n['status']}` | {files_str} | {n['notes']} |")
        lines.append("")

    lines.append("## 5. Performance Profiles & Bidirectional Sync Workflow")
    lines.append("")
    p60 = meta["target_profiles"]["action_60fps"]
    pz = meta["target_profiles"]["zorah_stress_30fps"]
    lines.append(f"- **60fps Action Level Profile**: {p60['hardware']}, `{p60['resolution']}`, budget `<= {p60['target_budget_ms']} ms` (hard `{p60['frame_budget_ms']} ms`), default `{p60['lighting_mode_default']}`, VLM pool `{p60['vlm_pool_mib']} MiB`, upload ring `{p60['vlm_upload_ring_mib']} MiB`.")
    lines.append(f"- **Zorah Stress Profile**: {pz['hardware']}, `{pz['resolution']}`, budget `<= {pz['frame_budget_ms']} ms`, VG chunks `{pz['vg_chunk_mib']} MiB` (`.mini` page `{pz['vg_page_kib']} KiB` invariant), LOD error `{pz['lod_pixel_error_px']} px`.")
    lines.append("")
    lines.append("```powershell")
    lines.append("# Full bidirectional audit & derivation preview")
    lines.append("python Scripts/uml_sync.py workflow --phase baseline")
    lines.append("")
    lines.append("# Phase gate check (CI returns exit code 1 until all phase invariants & targets pass)")
    lines.append("python Scripts/uml_sync.py verify --phase P0")
    lines.append("")
    lines.append("# Derive C++20 stubs & exact modification guide for a phase or single node")
    lines.append("python Scripts/uml_sync.py derive --phase P0 --write --out-dir docs/derived_stubs")
    lines.append("```")
    lines.append("")
    return "\n".join(lines)


def _extract_from_repo(repo_root: Path) -> dict[str, Any]:
    """Scan C++/Slang/HLSL/MSBuild files and extract structural UML facts."""
    extracted: dict[str, Any] = {
        "generated_at": datetime.now().isoformat(timespec="seconds"),
        "files": {},
        "classes": [],
        "namespaces": [],
        "includes": [],
        "shader_markers": [],
        "packages": [],
    }

    class_re = re.compile(r"^\s*(?:template\s*<[^>]+>\s*)?(class|struct)\s+([A-Za-z_][A-Za-z0-9_]*)\s*(?::\s*([^\{;]+?))?\s*(?:\{|$)")
    ns_re = re.compile(r"^\s*namespace\s+([A-Za-z_][A-Za-z0-9_:]*)\s*(?:\{|$)")
    inc_re = re.compile(r'^\s*#\s*include\s+[<"]([^">]+)[>"]')
    shader_stage_re = re.compile(r'\[shader\(\s*"([^"]+)"\s*\)\]')
    pkg_re = re.compile(r'<package\s+id="([^"]+)"\s+version="([^"]+)"')
    lib_re = re.compile(r'<AdditionalDependencies>([^<]+)</AdditionalDependencies>')

    for rel_root in SCAN_ROOTS:
        root_dir = repo_root / rel_root
        if not root_dir.exists():
            continue
        for path in sorted(root_dir.rglob("*")):
            if not path.is_file():
                continue
            rel = normalize_rel(path, repo_root)
            suffix = path.suffix.lower()

            if suffix in CODE_EXTENSIONS:
                raw = read_text_safe(path)
                clean = strip_cpp_comments_preserve_lines(raw)
                extracted["files"][rel] = {
                    "kind": "shader" if suffix in SHADER_EXTENSIONS else "cpp",
                    "line_count": len(raw.splitlines()),
                }

                for line_no, line in enumerate(clean.splitlines(), start=1):
                    m_cls = class_re.match(line)
                    if m_cls:
                        bases_raw = m_cls.group(3) or ""
                        bases = [
                            b.replace("public", "").replace("private", "").replace("protected", "").strip()
                            for b in bases_raw.split(",")
                            if b.strip()
                        ]
                        extracted["classes"].append({
                            "name": m_cls.group(2),
                            "kind": m_cls.group(1),
                            "bases": bases,
                            "file": rel,
                            "line": line_no,
                        })

                    m_ns = ns_re.match(line)
                    if m_ns:
                        extracted["namespaces"].append({
                            "name": m_ns.group(1),
                            "file": rel,
                            "line": line_no,
                        })

                    m_inc = inc_re.match(line)
                    if m_inc:
                        extracted["includes"].append({
                            "file": rel,
                            "line": line_no,
                            "header": m_inc.group(1),
                        })

                    if suffix in SHADER_EXTENSIONS:
                        for m_st in shader_stage_re.finditer(line):
                            extracted["shader_markers"].append({
                                "file": rel,
                                "line": line_no,
                                "marker": f"shader:{m_st.group(1)}",
                            })
                        for marker_name, pat in [
                            ("uint64_t", r"\buint64_t\b"),
                            ("FeedbackTexture2D", r"\bFeedbackTexture2D\b"),
                            ("RWTexture2D<uint64_t>", r"RWTexture2D\s*<\s*uint64_t\s*>"),
                            ("while(true)", r"while\s*\(\s*true\s*\)"),
                            ("ResourceDescriptorHeap", r"\bResourceDescriptorHeap\b"),
                        ]:
                            if re.search(pat, line):
                                extracted["shader_markers"].append({
                                    "file": rel,
                                    "line": line_no,
                                    "marker": marker_name,
                                })

            elif path.name == "packages.config" or suffix == ".vcxproj":
                raw = read_text_safe(path)
                clean = strip_xml_comments_preserve_lines(raw)
                extracted["files"][rel] = {
                    "kind": "msbuild",
                    "line_count": len(raw.splitlines()),
                }
                for line_no, line in enumerate(clean.splitlines(), start=1):
                    for m_pkg in pkg_re.finditer(line):
                        extracted["packages"].append({
                            "file": rel,
                            "line": line_no,
                            "package": m_pkg.group(1),
                            "version": m_pkg.group(2),
                        })
                    m_lib = lib_re.search(line)
                    if m_lib:
                        extracted["packages"].append({
                            "file": rel,
                            "line": line_no,
                            "package": m_lib.group(1).strip(),
                            "version": "lib",
                        })

    return extracted


def render_extracted_markdown(extracted: dict[str, Any], repo_root: Path) -> str:
    """Render reverse-extracted code facts and structural Mermaid summary."""
    lines: list[str] = []
    lines.append("# Reverse-Extracted Code UML Snapshot")
    lines.append("")
    lines.append(f"> Generated at `{extracted['generated_at']}` from live source under `MiniEngine/`.")
    lines.append("")
    lines.append(f"- Scanned files: **{len(extracted['files'])}**")
    lines.append(f"- Extracted classes/structs: **{len(extracted['classes'])}**")
    lines.append(f"- Extracted namespace blocks: **{len(extracted['namespaces'])}**")
    lines.append(f"- Active `#include` directives: **{len(extracted['includes'])}**")
    lines.append(f"- Shader capability markers: **{len(extracted['shader_markers'])}**")
    lines.append("")

    module_classes: dict[str, list[dict[str, Any]]] = {}
    for cls in extracted["classes"]:
        parts = cls["file"].split("/")
        mod = "/".join(parts[:3]) if len(parts) >= 3 else parts[0]
        module_classes.setdefault(mod, []).append(cls)

    lines.append("## Extracted Module & Type Overview")
    lines.append("")
    lines.append("```mermaid")
    lines.append("classDiagram")
    lines.append("    direction LR")
    for mod, cls_list in sorted(module_classes.items()):
        ns_id = re.sub(r"[^A-Za-z0-9_]", "_", mod)
        lines.append(f"    namespace {ns_id} {{")
        seen_names: set[str] = set()
        for c in cls_list[:18]:
            cname = c["name"]
            if cname in seen_names:
                continue
            seen_names.add(cname)
            lines.append(f"        class {ns_id}__{cname}")
        lines.append("    }")
    lines.append("```")
    lines.append("")

    lines.append("## Shader SM 6.3-6.6 Feature Markers Detected")
    lines.append("")
    lines.append("| Marker | File | Line |")
    lines.append("| :--- | :--- | ---: |")
    for m in extracted["shader_markers"]:
        lines.append(f"| `{m['marker']}` | [{m['file']}]({file_uri(repo_root, m['file'], m['line'])}) | {m['line']} |")
    lines.append("")
    return "\n".join(lines)


def _qualify_std_types(text: str) -> str:
    """Qualify common STL types in generated C++20 stubs."""
    for sym in ("shared_ptr", "unique_ptr", "unordered_map", "vector", "string"):
        text = re.sub(rf"(?<!std::)\b{sym}\b", f"std::{sym}", text)
    return text


def _cpp_signature_from_uml(raw_sig: str, is_interface: bool) -> str:
    """Convert UML method notation like '+Method(a, b) bool' into a C++20 declaration."""
    sig = raw_sig.lstrip("+-# ").strip()
    is_pure = is_interface or "*" in sig
    is_override = "override" in sig
    sig = sig.replace("*", "").replace("override", "").strip()

    m = re.match(r"^([A-Za-z_][A-Za-z0-9_:]*)\s*\(([^)]*)\)\s*(.*)$", sig)
    if not m:
        return f"void {sig}();"

    name = m.group(1)
    args_raw = m.group(2).strip()
    ret_raw = m.group(3).strip() or "void"
    ret_cpp = _qualify_std_types(re.sub(r"~([^~]+)~", r"<\1>", ret_raw))

    arg_type_hints = {
        "ctx": "CommandContext& ctx",
        "gfxContext": "GraphicsContext& gfxContext",
        "view": "const RenderView& view",
        "frame": "const FrameConstants& frame",
        "caps": "const DeviceCaps& caps",
        "desc": "const ProgramDesc& desc",
        "outLog": "std::string* outLog",
        "model": "const Model& model",
        "binder": "ProgramBinder& binder",
        "manifest": "const SceneManifest& manifest",
        "sun": "const DirectionalSunParams& sun",
        "sunParams": "const DirectionalSunParams& sunParams",
        "useWarp": "bool useWarp",
        "deltaT": "float deltaT",
        "passIdx": "uint32_t passIdx",
        "frameIndex": "uint32_t frameIndex",
        "pairId": "uint32_t pairId",
        "mip": "uint32_t mip",
        "tileIdx": "uint32_t tileIdx",
        "texId": "uint32_t texId",
        "path": "const std::string& path",
        "outPath": "const std::string& outPath",
        "vlmPath": "const std::string& vlmPath",
        "probePath": "const std::string& probePath",
    }
    cpp_args: list[str] = []
    if args_raw:
        for arg in args_raw.split(","):
            a = arg.strip()
            if not a:
                continue
            if " " in a:
                cpp_args.append(a)
            elif a in arg_type_hints:
                cpp_args.append(arg_type_hints[a])
            else:
                cpp_args.append(f"/* TODO: type */ int {a}")

    arg_str = ", ".join(cpp_args)
    suffix = " = 0;" if is_pure else (" override;" if is_override else ";")
    prefix = "virtual " if (is_pure or is_override) else ""
    return f"{prefix}{ret_cpp} {name}({arg_str}){suffix}"


def _cpp_field_from_uml(raw_field: str) -> str:
    """Convert UML field string into a valid C++20 member declaration."""
    fld = raw_field.lstrip("+-# ").strip()
    fld = _qualify_std_types(re.sub(r"~([^~]+)~", r"<\1>", fld))
    if "=" in fld:
        return f"{fld};"
    return f"{fld}{{}};"


def _namespace_for_node(node: dict[str, Any]) -> str:
    """Choose C++ namespace name for derived stub."""
    layer = node["layer"]
    mapping = {
        "Apps": "NyxApp",
        "Core_RHI_Platform": "Graphics",
        "Core_ShaderCompiler": "Graphics::Shaders",
        "Model_LightingPolicy": "Renderer",
        "Model_Rendering_SM62": "Renderer",
        "Model_Streaming_VT": "TextureStreaming",
        "Model_BakedGI_Runtime": "Renderer::BakedGI",
        "Model_OfflineBaker": "Renderer::Baker",
    }
    return mapping.get(layer, "Nyx")


def generate_cpp_stub(node: dict[str, Any], header_rel: str, spec: dict[str, Any]) -> tuple[str, str | None]:
    """Build C++20 header and optional source stub text for a new/interface node."""
    nid = node["id"]
    is_iface = node["kind"] == "interface"
    ns = _namespace_for_node(node)
    bases = node.get("inherits", [])
    base_clause = (" : public " + ", public ".join(bases)) if bases else ""
    kw = "struct" if node["kind"] == "struct" else "class"

    h_lines: list[str] = [
        "#pragma once",
        f"// @uml-node: {nid}",
        f"// @uml-phase: {node['phase']}",
        f"// @uml-status: {node['status']}",
        f"// Notes: {node['notes']}",
        "",
        "#include <cstdint>",
        "#include <memory>",
        "#include <string>",
        "#include <vector>",
        "",
    ]
    for b in bases:
        h_lines.append(f'#include "{b}.h"')
    if bases:
        h_lines.append("")

    h_lines.append(f"namespace {ns}")
    h_lines.append("{")
    h_lines.append(f"    {kw} {nid}{base_clause}")
    h_lines.append("    {")
    h_lines.append("    public:")
    if is_iface:
        h_lines.append(f"        virtual ~{nid}() = default;")
    for mth in node.get("methods", []):
        h_lines.append(f"        {_cpp_signature_from_uml(mth, is_iface)}")
    if not is_iface and node.get("fields"):
        h_lines.append("")
        h_lines.append("    private:")
        for fld in node.get("fields", []):
            h_lines.append(f"        {_cpp_field_from_uml(fld)}")
    h_lines.append("    };")
    h_lines.append(f"}} // namespace {ns}")
    h_lines.append("")

    cpp_text: str | None = None
    cpp_files = [f for f in node.get("files", []) if f.endswith(".cpp")]
    if not is_iface and cpp_files:
        header_name = Path(header_rel).name
        c_lines: list[str] = [
            f"// @uml-node: {nid}",
            f"// @uml-phase: {node['phase']}",
            f'#include "{header_name}"',
            "",
            f"namespace {ns}",
            "{",
            f"    // TODO: Implement {nid} methods derived from toaster_architecture_spec.json",
            f"}} // namespace {ns}",
            "",
        ]
        cpp_text = "\n".join(c_lines)

    return "\n".join(h_lines), cpp_text


def run_derive(
    spec: dict[str, Any],
    repo_root: Path,
    phase: str,
    node_filter: str | None,
    write_stubs: bool,
    out_dir: Path,
    guide_out: Path,
    force: bool = False,
) -> None:
    """Derive C++20 stubs for new/interface nodes and modification guides for existing nodes."""
    target_rank = PHASE_ORDER[phase]
    selected: list[dict[str, Any]] = []
    for node in spec["nodes"]:
        if node_filter and node["id"] != node_filter:
            continue
        if phase == "all" or PHASE_ORDER[node["phase"]] <= target_rank:
            if node["status"] != "retained":
                selected.append(node)

    guide: list[str] = [
        f"# Code Derivation & Modification Guide (Scope: `{phase}`)",
        "",
        f"> Derived from [toaster_architecture_spec.json]({file_uri(repo_root, 'docs/toaster_architecture_spec.json')})",
        "",
    ]

    created_files: list[str] = []
    for node in selected:
        nid = node["id"]
        st = node["status"]
        guide.append(f"## `{nid}` (`{st}`, Phase `{node['phase']}`)")
        guide.append("")
        guide.append(f"- **Notes**: {node['notes']}")
        guide.append("- **Target Files**: " + ", ".join(f"`{f}`" for f in node["files"]))

        if st in {"new", "interface"}:
            headers = [f for f in node["files"] if f.endswith(".h")]
            header_rel = headers[0] if headers else node["files"][0]
            h_text, cpp_text = generate_cpp_stub(node, header_rel, spec)

            guide.append("- **Derived C++20 Stub Preview**:")
            guide.append("```cpp")
            guide.extend(h_text.splitlines())
            guide.append("```")

            if write_stubs:
                for f_rel in node["files"]:
                    target_path = out_dir / Path(f_rel)
                    target_path.parent.mkdir(parents=True, exist_ok=True)
                    if target_path.exists() and not force:
                        existing = read_text_safe(target_path)
                        if "@uml-node:" not in existing:
                            print(f"[derive] SKIP non-stub existing file: {target_path}")
                            continue
                    if f_rel.endswith(".cpp") and cpp_text is not None:
                        target_path.write_text(cpp_text, encoding="utf-8")
                        created_files.append(target_path.as_posix())
                    elif f_rel.endswith(".h"):
                        target_path.write_text(h_text, encoding="utf-8")
                        created_files.append(target_path.as_posix())
        else:
            # Modified or Removed node: pinpoint live file:line anchors in repo
            guide.append("- **Live Codebase Anchors & Action Items**:")
            for f_rel in node["files"]:
                fpath = repo_root / f_rel
                if not fpath.exists():
                    guide.append(f"  - MISSING FILE `{f_rel}`")
                    continue
                raw = read_text_safe(fpath)
                clean = strip_xml_comments_preserve_lines(raw) if (fpath.name == "packages.config" or fpath.suffix == ".vcxproj") else strip_cpp_comments_preserve_lines(raw)
                for anchor in node.get("existing_anchors", []):
                    hits = find_pattern_lines(clean, re.escape(anchor))
                    for ln, snippet in hits[:3]:
                        guide.append(f"  - Anchor `{anchor}` at [{f_rel}:{ln}]({file_uri(repo_root, f_rel, ln)}): `{snippet[:90]}`")
                for sym in node.get("target_symbols", []):
                    hits = find_pattern_lines(clean, rf"\b{re.escape(sym)}\b")
                    if not hits:
                        guide.append(f"  - **TODO Add/Refactor** `{sym}` in [{f_rel}]({file_uri(repo_root, f_rel)})")
        guide.append("")

    guide_out.parent.mkdir(parents=True, exist_ok=True)
    guide_out.write_text("\n".join(guide), encoding="utf-8")
    print(f"[derive] Wrote guide: {guide_out}")
    if write_stubs:
        print(f"[derive] Wrote {len(created_files)} stub files under {out_dir}")


def _check_invariant(inv: dict[str, Any], repo_root: Path) -> list[dict[str, Any]]:
    """Evaluate a single architectural invariant and return list of violation dicts."""
    violations: list[dict[str, Any]] = []
    itype = inv["type"]

    def _scan_file(rel: str, pattern: str, forbidden: bool) -> None:
        fpath = repo_root / rel
        if not fpath.exists():
            if not forbidden:
                violations.append({"file": rel, "line": 1, "detail": f"Required file missing for `{pattern}`"})
            return
        raw = read_text_safe(fpath)
        if fpath.name == "packages.config" or fpath.suffix == ".vcxproj":
            clean = strip_xml_comments_preserve_lines(raw)
        else:
            clean = strip_cpp_comments_preserve_lines(raw)
        hits = find_pattern_lines(clean, pattern)
        if forbidden:
            for ln, snippet in hits:
                violations.append({"file": rel, "line": ln, "detail": snippet[:100]})
        else:
            if not hits:
                violations.append({"file": rel, "line": 1, "detail": f"Missing required pattern `{pattern}`"})

    if itype == "forbidden_pattern_in_files":
        for rel in inv["files"]:
            _scan_file(rel, inv["pattern"], forbidden=True)
    elif itype == "required_pattern_in_file":
        _scan_file(inv["file"], inv["pattern"], forbidden=False)
    elif itype == "forbidden_pattern_in_globs":
        excludes = {e.replace("\\", "/") for e in inv.get("exclude_files", [])}
        seen: set[str] = set()
        for g in inv["globs"]:
            for p in sorted(repo_root.glob(g)):
                if not p.is_file():
                    continue
                rel = normalize_rel(p, repo_root)
                if rel in excludes or rel in seen:
                    continue
                seen.add(rel)
                _scan_file(rel, inv["pattern"], forbidden=True)
    elif itype == "composite":
        for g in inv.get("forbidden_globs", []):
            for p in sorted(repo_root.glob(g)):
                if p.is_file():
                    _scan_file(normalize_rel(p, repo_root), inv["forbidden_pattern"], forbidden=True)
        for req in inv.get("required_files_symbols", []):
            _scan_file(req["file"], req["pattern"], forbidden=False)

    return violations


def run_verify(
    spec: dict[str, Any],
    extracted: dict[str, Any],
    repo_root: Path,
    phase: str,
    out_path: Path,
) -> int:
    """Verify UML spec vs extracted code and generate audit report. Returns 0 on pass, 1 on failure."""
    target_rank = PHASE_ORDER[phase]
    spec_errors: list[dict[str, Any]] = []
    node_statuses: dict[str, str] = {}
    node_findings: list[dict[str, Any]] = []

    for node in spec["nodes"]:
        nid = node["id"]
        st = node["status"]
        n_rank = PHASE_ORDER[node["phase"]]

        # 1. Anchor integrity check (always enforced for retained & modified nodes)
        if st in {"retained", "modified"}:
            missing_anchors: list[str] = []
            for f_rel in node["files"]:
                fpath = repo_root / f_rel
                if not fpath.exists():
                    spec_errors.append({"node": nid, "file": f_rel, "detail": "Existing file not found"})
                    missing_anchors.append(f_rel)
            if not missing_anchors and node.get("existing_anchors"):
                combined_clean = ""
                for f_rel in node["files"]:
                    fp = repo_root / f_rel
                    raw = read_text_safe(fp)
                    combined_clean += "\n" + (
                        strip_xml_comments_preserve_lines(raw)
                        if (fp.name == "packages.config" or fp.suffix == ".vcxproj")
                        else strip_cpp_comments_preserve_lines(raw)
                    )
                for anchor in node["existing_anchors"]:
                    if not re.search(re.escape(anchor), combined_clean):
                        spec_errors.append({"node": nid, "file": node["files"][0], "detail": f"Anchor '{anchor}' not found"})

        # 2. Target completeness check
        if st == "retained":
            node_statuses[nid] = "VERIFIED"
            continue

        if st == "removed":
            still_present = False
            for f_rel in node["files"]:
                fp = repo_root / f_rel
                if fp.exists():
                    raw = read_text_safe(fp)
                    clean = strip_xml_comments_preserve_lines(raw) if (fp.name == "packages.config" or fp.suffix == ".vcxproj") else strip_cpp_comments_preserve_lines(raw)
                    for anchor in node.get("existing_anchors", []):
                        for ln, snip in find_pattern_lines(clean, re.escape(anchor)):
                            still_present = True
                            node_findings.append({"node": nid, "severity": "FAIL" if target_rank >= n_rank else "PENDING", "file": f_rel, "line": ln, "detail": f"Pending removal: {snip[:80]}"})
            node_statuses[nid] = ("DRIFT_OR_FAIL" if target_rank >= n_rank else "PENDING_IMPL") if still_present else "VERIFIED"
            continue

        # For new / interface / modified nodes
        missing_targets: list[tuple[str, str]] = []
        combined_target_text = ""
        for f_rel in node["files"]:
            fp = repo_root / f_rel
            if fp.exists():
                combined_target_text += "\n" + strip_cpp_comments_preserve_lines(read_text_safe(fp))
            else:
                missing_targets.append((f_rel, "Target file not created yet"))

        for sym in node.get("target_symbols", []):
            if not re.search(rf"\b{re.escape(sym)}\b", combined_target_text):
                missing_targets.append((node["files"][0], f"Missing target symbol `{sym}`"))

        if not missing_targets:
            node_statuses[nid] = "VERIFIED"
        else:
            sev = "FAIL" if (phase != "baseline" and target_rank >= n_rank) else "PENDING"
            node_statuses[nid] = "DRIFT_OR_FAIL" if sev == "FAIL" else "PENDING_IMPL"
            for f_rel, det in missing_targets:
                node_findings.append({"node": nid, "severity": sev, "file": f_rel, "line": 1, "detail": det})

    # 3. Evaluate invariants
    inv_results: list[dict[str, Any]] = []
    active_inv_fails = 0
    for inv in spec["invariants"]:
        inv_rank = PHASE_ORDER[inv["phase"]]
        hits = _check_invariant(inv, repo_root)
        if not hits:
            status = "PASS"
        elif phase != "baseline" and target_rank >= inv_rank:
            status = "FAIL"
            active_inv_fails += 1
        else:
            status = "PENDING"
        inv_results.append({"inv": inv, "status": status, "hits": hits})

    active_node_fails = sum(1 for f in node_findings if f["severity"] == "FAIL")

    # 4. Forbidden architectural boundary check (from spec["edges"] where type == "forbids")
    node_map = {n["id"]: n for n in spec["nodes"]}
    boundary_violations: list[dict[str, Any]] = []
    for edge in spec["edges"]:
        if edge["type"] != "forbids":
            continue
        src_node = node_map.get(edge["from"])
        dst_node = node_map.get(edge["to"])
        if not src_node or not dst_node:
            continue
        src_files = set(src_node.get("files", []))
        dst_headers = {Path(f).name.lower() for f in dst_node.get("files", [])}
        for inc in extracted.get("includes", []):
            if inc["file"] in src_files and Path(inc["header"]).name.lower() in dst_headers:
                boundary_violations.append({
                    "from": edge["from"],
                    "to": edge["to"],
                    "file": inc["file"],
                    "line": inc["line"],
                    "detail": f"#include \"{inc['header']}\" ({edge['label']})",
                })

    active_boundary_fails = 0
    if phase != "baseline":
        for bv in boundary_violations:
            src_rank = PHASE_ORDER[node_map[bv["from"]]["phase"]]
            if target_rank >= src_rank:
                active_boundary_fails += 1

    exit_code = 1 if (spec_errors or active_inv_fails > 0 or active_node_fails > 0 or active_boundary_fails > 0) else 0

    # Render audit report
    rep: list[str] = [
        f"# Nyx UML <-> Code Bidirectional Audit Report (`phase={phase}`)",
        "",
        f"> Generated `{extracted['generated_at']}` · Spec: [toaster_architecture_spec.json]({file_uri(repo_root, 'docs/toaster_architecture_spec.json')})",
        "",
        "## 1. Executive Summary",
        "",
        "| Check Category | Passed / Verified | Pending | Failed / Drift |",
        "| :--- | ---: | ---: | ---: |",
        f"| **Baseline Spec Anchors** | {len([n for n in spec['nodes'] if n['status'] in ('retained','modified')]) - len(spec_errors)} | 0 | {len(spec_errors)} |",
        f"| **Architecture Nodes ({len(spec['nodes'])})** | {sum(1 for s in node_statuses.values() if s == 'VERIFIED')} | {sum(1 for s in node_statuses.values() if s == 'PENDING_IMPL')} | {sum(1 for s in node_statuses.values() if s == 'DRIFT_OR_FAIL')} |",
        f"| **Invariants (`INV-001`..`INV-009`)** | {sum(1 for r in inv_results if r['status'] == 'PASS')} | {sum(1 for r in inv_results if r['status'] == 'PENDING')} | {sum(1 for r in inv_results if r['status'] == 'FAIL')} |",
        f"| **Forbidden Boundaries (`forbids` edges)** | {len([e for e in spec['edges'] if e['type'] == 'forbids']) - len(boundary_violations)} | {len(boundary_violations) - active_boundary_fails} | {active_boundary_fails} |",
        "",
    ]

    if spec_errors:
        rep.append("## Spec Anchor Errors (`SPEC_ERROR`)")
        rep.append("")
        for err in spec_errors:
            rep.append(f"- `{err['node']}` ({err['file']}): {err['detail']}")
        rep.append("")

    rep.append("## 2. Live UML Sync Status Map")
    rep.append("")
    rep.append("```mermaid")
    rep.append("flowchart LR")
    for layer in spec["layers"]:
        lid = layer["id"]
        rep.append(f"    subgraph {lid}")
        for n in spec["nodes"]:
            if n["layer"] == lid:
                nid = n["id"]
                rep.append(f"        {nid}[\"{nid} ({n['phase']})\"]")
        rep.append("    end")
    rep.append("    classDef stVerified fill:#e8f5e9,stroke:#2e7d32,color:#1b5e20")
    rep.append("    classDef stPending fill:#eceff1,stroke:#546e7a,color:#263238")
    rep.append("    classDef stFail fill:#ffebee,stroke:#c62828,stroke-width:2px,color:#b71c1c")
    cls_map = {"VERIFIED": "stVerified", "PENDING_IMPL": "stPending", "DRIFT_OR_FAIL": "stFail"}
    for nid, st in node_statuses.items():
        rep.append(f"    class {nid} {cls_map[st]}")
    rep.append("```")
    rep.append("")

    rep.append("## 3. Invariant Verification (`INV-001`..`INV-009`)")
    rep.append("")
    rep.append("| ID | Phase | Status | Hits | Rule | Remediation |")
    rep.append("| :--- | :---: | :---: | ---: | :--- | :--- |")
    for r in inv_results:
        inv = r["inv"]
        rep.append(f"| `{inv['id']}` | `{inv['phase']}` | **{r['status']}** | {len(r['hits'])} | {inv['title']} | {inv['remediation']} |")
    rep.append("")

    rep.append("### Pinpoint `file:line` Diagnostics for Invariants")
    rep.append("")
    for r in inv_results:
        inv = r["inv"]
        if not r["hits"]:
            continue
        rep.append(f"- **`{inv['id']}` ({r['status']}, {len(r['hits'])} hits)**: {inv['title']}")
        for h in r["hits"][:25]:
            rep.append(f"  - [{h['file']}:{h['line']}]({file_uri(repo_root, h['file'], h['line'])}): `{h['detail']}`")
        if len(r["hits"]) > 25:
            rep.append(f"  - *... and {len(r['hits']) - 25} more occurrences*")
    rep.append("")

    if boundary_violations:
        rep.append("## 3b. Forbidden Boundary Violations (`forbids` edges)")
        rep.append("")
        for bv in boundary_violations:
            rep.append(f"- `{bv['from']}` -> `{bv['to']}` at [{bv['file']}:{bv['line']}]({file_uri(repo_root, bv['file'], bv['line'])}): `{bv['detail']}`")
        rep.append("")

    rep.append("## 4. Node Target Readiness (`derive` Backlog)")
    rep.append("")
    rep.append("| Node | Phase | Sync State | Sample Finding / File |")
    rep.append("| :--- | :---: | :---: | :--- |")
    findings_by_node: dict[str, list[dict[str, Any]]] = {}
    for f in node_findings:
        findings_by_node.setdefault(f["node"], []).append(f)
    for n in spec["nodes"]:
        nid = n["id"]
        st = node_statuses[nid]
        nf = findings_by_node.get(nid, [])
        sample = f"[{nf[0]['file']}:{nf[0]['line']}]({file_uri(repo_root, nf[0]['file'], nf[0]['line'])}) — {nf[0]['detail']}" if nf else "All checks satisfied"
        rep.append(f"| `{nid}` | `{n['phase']}` | `{st}` | {sample} |")
    rep.append("")

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text("\n".join(rep), encoding="utf-8")
    print(f"[verify] Wrote audit report: {out_path} (exit={exit_code}, spec_errors={len(spec_errors)}, inv_fails={active_inv_fails}, node_fails={active_node_fails})")
    return exit_code


def main() -> int:
    parser = argparse.ArgumentParser(description="Nyx Toaster UML <-> Code bidirectional sync tool")
    sub = parser.add_subparsers(dest="command", required=True)

    p_render = sub.add_parser("render", help="Render color-coded Mermaid UML Markdown from JSON spec")
    p_render.add_argument("--spec", default="docs/toaster_architecture_spec.json")
    p_render.add_argument("--out", default="docs/ToasterArchitectureUML.md")

    p_derive = sub.add_parser("derive", help="Derive C++20 stubs and modification guides from UML spec")
    p_derive.add_argument("--spec", default="docs/toaster_architecture_spec.json")
    p_derive.add_argument("--phase", choices=["P0", "P1", "P2", "P3", "all"], default="P0")
    p_derive.add_argument("--node", default=None)
    mode_grp = p_derive.add_mutually_exclusive_group()
    mode_grp.add_argument("--dry-run", action="store_true", default=True)
    mode_grp.add_argument("--write", action="store_true")
    p_derive.add_argument("--out-dir", default="docs/derived_stubs")
    p_derive.add_argument("--guide-out", default=None)
    p_derive.add_argument("--force", action="store_true")

    p_extract = sub.add_parser("extract", help="Reverse-extract structural facts from codebase")
    p_extract.add_argument("--repo", default=".")
    p_extract.add_argument("--out-json", default="docs/extracted_code_uml.json")
    p_extract.add_argument("--out-md", default="docs/ExtractedCodeUML.md")

    p_verify = sub.add_parser("verify", help="Verify codebase and invariants against UML spec")
    p_verify.add_argument("--spec", default="docs/toaster_architecture_spec.json")
    p_verify.add_argument("--extracted", default="docs/extracted_code_uml.json")
    p_verify.add_argument("--phase", choices=["baseline", "P0", "P1", "P2", "P3", "all"], default="baseline")
    p_verify.add_argument("--out", default="docs/UmlCodeAuditReport.md")

    p_wf = sub.add_parser("workflow", help="Run render -> extract -> verify -> derive (dry-run P0)")
    p_wf.add_argument("--spec", default="docs/toaster_architecture_spec.json")
    p_wf.add_argument("--phase", choices=["baseline", "P0", "P1", "P2", "P3", "all"], default="baseline")

    args = parser.parse_args()
    repo_root = Path.cwd().resolve()

    if args.command == "render":
        spec = json.loads(read_text_safe(repo_root / args.spec))
        out = repo_root / args.out
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(render_uml_markdown(spec, repo_root), encoding="utf-8")
        print(f"[render] Wrote {out}")
        return 0

    if args.command == "extract":
        r_root = Path(args.repo).resolve()
        extracted = _extract_from_repo(r_root)
        out_json = r_root / args.out_json
        out_md = r_root / args.out_md
        out_json.parent.mkdir(parents=True, exist_ok=True)
        out_json.write_text(json.dumps(extracted, indent=2), encoding="utf-8")
        out_md.write_text(render_extracted_markdown(extracted, r_root), encoding="utf-8")
        print(f"[extract] Wrote {out_json} and {out_md}")
        return 0

    if args.command == "derive":
        spec = json.loads(read_text_safe(repo_root / args.spec))
        guide_out = repo_root / (args.guide_out or f"docs/DerivationGuide_{args.phase}.md")
        run_derive(
            spec=spec,
            repo_root=repo_root,
            phase=args.phase,
            node_filter=args.node,
            write_stubs=bool(args.write),
            out_dir=repo_root / args.out_dir,
            guide_out=guide_out,
            force=bool(args.force),
        )
        return 0

    if args.command == "verify":
        spec = json.loads(read_text_safe(repo_root / args.spec))
        ext_path = repo_root / args.extracted
        extracted = json.loads(read_text_safe(ext_path)) if ext_path.exists() else _extract_from_repo(repo_root)
        return run_verify(spec, extracted, repo_root, args.phase, repo_root / args.out)

    if args.command == "workflow":
        spec = json.loads(read_text_safe(repo_root / args.spec))
        uml_out = repo_root / "docs/ToasterArchitectureUML.md"
        uml_out.write_text(render_uml_markdown(spec, repo_root), encoding="utf-8")
        print(f"[render] Wrote {uml_out}")

        extracted = _extract_from_repo(repo_root)
        ext_json = repo_root / "docs/extracted_code_uml.json"
        ext_md = repo_root / "docs/ExtractedCodeUML.md"
        ext_json.write_text(json.dumps(extracted, indent=2), encoding="utf-8")
        ext_md.write_text(render_extracted_markdown(extracted, repo_root), encoding="utf-8")
        print(f"[extract] Wrote {ext_json} and {ext_md}")

        rc = run_verify(spec, extracted, repo_root, args.phase, repo_root / "docs/UmlCodeAuditReport.md")
        run_derive(
            spec=spec,
            repo_root=repo_root,
            phase="P0",
            node_filter=None,
            write_stubs=False,
            out_dir=repo_root / "docs/derived_stubs",
            guide_out=repo_root / "docs/DerivationGuide_P0.md",
        )
        return rc

    return 1


if __name__ == "__main__":
    sys.exit(main())
