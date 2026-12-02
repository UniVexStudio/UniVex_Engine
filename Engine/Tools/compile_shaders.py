#!/usr/bin/env python3
# Copyright (c) 2026 Westward Studio. All Rights Reserved.
"""Single-source AfterlightEngine shader validator & cross-compiler (GLSL -> SPIR-V / GLES3 / HLSL / MSL).

Discovers built-in or project `.glsl` shaders, splits combined `#ifdef VERTEX_SHADER` /
`#ifdef FRAGMENT_SHADER` files into per-stage sources, validates preprocessor/brace integrity,
and invokes `glslangValidator` or `glslc` (plus optional `spirv-cross`) when present on PATH.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple


DEFAULT_SHADER_DIR = Path(__file__).resolve().parents[1] / "Runtime" / "RHI" / "Shader" / "built_in"

STAGE_EXTENSIONS = {
    "vert": ".vert",
    "frag": ".frag",
    "comp": ".comp",
    "geom": ".geom",
}

_KNOWN_ENGINE_MACROS: Set[str] = {
    "VERTEX_SHADER",
    "FRAGMENT_SHADER",
    "COMPUTE_SHADER",
    "GEOMETRY_SHADER",
    "AE_VULKAN",
    "AE_GL_ES",
    "AE_BACKEND_GL",
    "AE_MOBILE",
    "AE_DEBUG",
    "AE_MOBILE_PROFILE",
    "AE_COMPATIBILITY",
    "AE_EARLY_Z",
    "AE_INSTANCED",
    "AE_INDIRECT_INSTANCED",
    "AE_ALPHA_CUTOUT",
    "AE_TM_LEAN",
    "AE_WBOIT",
    "AE_VFX_VERTEX_FALLBACK",
    "AE_VFX_TRANSLUCENT",
    "AE_MATERIAL_GRAPH",
    "AE_MATERIAL_GRAPH_VERTEX",
    "AE_GRAPH_WRITES_NORMAL",
}

_OPAQUE_TYPE_PREFIXES = (
    "sampler",
    "isampler",
    "usampler",
    "image",
    "iimage",
    "uimage",
    "subpassInput",
)

_NON_TYPE_QUALIFIERS: Set[str] = {
    "uniform",
    "in",
    "out",
    "inout",
    "flat",
    "smooth",
    "noperspective",
    "centroid",
    "sample",
    "patch",
    "invariant",
    "precise",
    "highp",
    "mediump",
    "lowp",
    "readonly",
    "writeonly",
    "coherent",
    "volatile",
    "restrict",
}


def detect_stages(source: str) -> List[str]:
    stages: List[str] = []
    if re.search(r"#\s*(?:ifdef|if\s+defined\s*\(?)\s*VERTEX_SHADER\b", source):
        stages.append("vert")
    if re.search(r"#\s*(?:ifdef|if\s+defined\s*\(?)\s*FRAGMENT_SHADER\b", source):
        stages.append("frag")
    if re.search(r"layout\s*\([^)]*local_size_x", source):
        if "comp" not in stages:
            stages.append("comp")
    return stages


def _strip_comments_preserve_newlines(text: str) -> str:
    out: List[str] = []
    i = 0
    n = len(text)
    in_str = False
    while i < n:
        ch = text[i]
        if in_str:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(text[i + 1])
                i += 2
                continue
            if ch == '"':
                in_str = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            out.append(ch)
            i += 1
            continue
        if ch == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                out.append(" ")
                i += 1
            continue
        if ch == "/" and i + 1 < n and text[i + 1] == "*":
            out.append("  ")
            i += 2
            while i < n and not (text[i] == "*" and i + 1 < n and text[i + 1] == "/"):
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
            if i + 1 < n:
                out.append("  ")
                i += 2
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def _eval_preprocessor_expr(expr: str, macros: Dict[str, int]) -> Optional[int]:
    # Check whether every macro identifier in the expression is either known or defined.
    # Avoid touching expressions referencing user-defined custom macros outside `macros` & `_KNOWN_ENGINE_MACROS`.
    cleaned = re.sub(r"//.*", "", expr)
    cleaned = re.sub(r"/\*.*?\*/", " ", cleaned)

    tokens = re.findall(r"defined\s*\(\s*[A-Za-z_]\w*\s*\)|defined\s+[A-Za-z_]\w*|[A-Za-z_]\w*|==|!=|<=|>=|&&|\|\||[()!<>+\-*/]|[0-9]+", cleaned)
    if not tokens:
        return None

    py_parts: List[str] = []
    for tok in tokens:
        if tok.startswith("defined"):
            m = re.match(r"defined\s*(?:\(\s*([A-Za-z_]\w*)\s*\)|\s+([A-Za-z_]\w*))", tok)
            assert m is not None
            name = m.group(1) or m.group(2)
            if name not in macros and name not in _KNOWN_ENGINE_MACROS:
                return None
            py_parts.append("1" if macros.get(name, 0) != 0 else "0")
        elif tok == "&&":
            py_parts.append("and")
        elif tok == "||":
            py_parts.append("or")
        elif tok == "!":
            py_parts.append("not")
        elif re.match(r"^[A-Za-z_]\w*$", tok):
            if tok not in macros and tok not in _KNOWN_ENGINE_MACROS:
                return None
            py_parts.append(str(macros.get(tok, 0)))
        else:
            py_parts.append(tok)

    py_expr = " ".join(py_parts)
    try:
        val = eval(py_expr, {"__builtins__": {}}, {})  # noqa: S307
        return 1 if bool(val) else 0
    except Exception:
        return None


def _prune_preprocessor(source: str, macros: Dict[str, int]) -> str:
    """Evaluates conditionals that reference stage/engine macros, keeping active branch lines."""
    lines = source.splitlines(keepends=True)
    # Join backslash line continuations only conceptually when checking # directives; in built-ins directives are single-line.
    # Each stack frame: (parent_active, branch_known, taken_or_active, this_branch_active)
    stack: List[Tuple[bool, bool, bool, bool]] = []
    local_macros = dict(macros)
    out: List[str] = []

    def all_active() -> bool:
        return all(frame[3] for frame in stack)

    for line in lines:
        stripped = line.strip()
        if stripped.startswith("#"):
            m_ver = re.match(r"^#\s*version\b", stripped)
            if m_ver:
                continue

            m_ifdef = re.match(r"^#\s*(ifdef|ifndef)\s+([A-Za-z_]\w*)\b", stripped)
            m_if = re.match(r"^#\s*if\s+(.+)$", stripped)
            m_elif = re.match(r"^#\s*elif\s+(.+)$", stripped)
            m_else = re.match(r"^#\s*else\b", stripped)
            m_endif = re.match(r"^#\s*endif\b", stripped)

            if m_ifdef:
                kind, name = m_ifdef.group(1), m_ifdef.group(2)
                parent = all_active()
                if name in local_macros or name in _KNOWN_ENGINE_MACROS:
                    is_def = name in local_macros and local_macros[name] != 0
                    # Note: for #ifdef NAME, check presence in defined set (`local_macros` where value != None) or nonzero engine define.
                    # Treat engine variant flags in `local_macros` with value 0 (unless stage/AE_MOBILE=0?) carefully:
                    # In AE, ShaderManager only defines AE_MOBILE="0"/"1", AE_DEBUG="0"/"1", AE_BACKEND_GL="1", VERTEX_SHADER="1".
                    # Option flags like AE_COMPATIBILITY / AE_WBOIT / AE_INSTANCED are ONLY defined when active!
                    is_def = name in macros and (
                        name not in ("AE_MOBILE", "AE_DEBUG", "VERTEX_SHADER", "FRAGMENT_SHADER", "COMPUTE_SHADER", "GEOMETRY_SHADER", "AE_VULKAN", "AE_GL_ES", "AE_BACKEND_GL")
                        or macros[name] != 0
                    )
                    if name in local_macros and name not in macros:
                        is_def = True
                    cond = is_def if kind == "ifdef" else (not is_def)
                    stack.append((parent, True, cond, parent and cond))
                    continue
                else:
                    stack.append((parent, False, True, parent))
                    if parent:
                        out.append(line)
                    continue

            if m_if:
                parent = all_active()
                eval_map = dict(local_macros)
                val = _eval_preprocessor_expr(m_if.group(1), eval_map)
                if val is not None:
                    cond = val != 0
                    stack.append((parent, True, cond, parent and cond))
                    continue
                else:
                    stack.append((parent, False, True, parent))
                    if parent:
                        out.append(line)
                    continue

            if m_elif:
                if not stack:
                    out.append(line)
                    continue
                parent, known, any_taken, _ = stack.pop()
                if known:
                    if any_taken:
                        stack.append((parent, True, True, False))
                    else:
                        val = _eval_preprocessor_expr(m_elif.group(1), local_macros)
                        if val is not None:
                            cond = val != 0
                            stack.append((parent, True, cond, parent and cond))
                        else:
                            stack.append((parent, False, True, parent))
                            if parent:
                                out.append(f"#if {m_elif.group(1)}\n")
                    continue
                else:
                    stack.append((parent, False, True, parent))
                    if parent:
                        out.append(line)
                    continue

            if m_else:
                if not stack:
                    out.append(line)
                    continue
                parent, known, any_taken, _ = stack.pop()
                if known:
                    this_active = parent and (not any_taken)
                    stack.append((parent, True, True, this_active))
                    continue
                else:
                    stack.append((parent, False, True, parent))
                    if parent:
                        out.append(line)
                    continue

            if m_endif:
                if not stack:
                    out.append(line)
                    continue
                parent, known, _, _ = stack.pop()
                if known:
                    continue
                else:
                    if parent:
                        out.append(line)
                    continue

            if all_active():
                m_def = re.match(r"^#\s*define\s+([A-Za-z_]\w*)(?:\s+([0-9]+))?\s*(?://.*)?$", stripped)
                if m_def:
                    local_macros[m_def.group(1)] = int(m_def.group(2) or "1")
                elif re.match(r"^#\s*undef\s+([A-Za-z_]\w*)\b", stripped):
                    uname = re.match(r"^#\s*undef\s+([A-Za-z_]\w*)\b", stripped).group(1)
                    local_macros.pop(uname, None)
                out.append(line)
            continue

        if all_active():
            out.append(line)

    return "".join(out)


def _replace_vulkan_builtins(text: str) -> str:
    """Replaces gl_VertexID/gl_InstanceID with gl_VertexIndex/gl_InstanceIndex outside comments/strings."""
    out: List[str] = []
    i = 0
    n = len(text)
    in_str = False
    while i < n:
        ch = text[i]
        if in_str:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(text[i + 1])
                i += 2
                continue
            if ch == '"':
                in_str = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            out.append(ch)
            i += 1
            continue
        if ch == "/" and i + 1 < n and text[i + 1] == "/":
            start = i
            while i < n and text[i] != "\n":
                i += 1
            out.append(text[start:i])
            continue
        if ch == "/" and i + 1 < n and text[i + 1] == "*":
            start = i
            i += 2
            while i < n and not (text[i] == "*" and i + 1 < n and text[i + 1] == "/"):
                i += 1
            if i + 1 < n:
                i += 2
            out.append(text[start:i])
            continue
        if ch.isalpha() or ch == "_":
            start = i
            while i < n and (text[i].isalnum() or text[i] == "_"):
                i += 1
            word = text[start:i]
            if word == "gl_VertexID":
                out.append("gl_VertexIndex")
            elif word == "gl_InstanceID":
                out.append("gl_InstanceIndex")
            else:
                out.append(word)
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def _split_top_level_segments(text: str) -> List[Tuple[str, bool]]:
    """Splits source into (chunk, is_top_level_decl_statement) pairs, keeping # directives and blocks intact."""
    segments: List[Tuple[str, bool]] = []
    n = len(text)
    i = 0
    seg_start = 0
    brace_depth = 0
    paren_depth = 0
    in_str = False
    saw_brace_in_stmt = False

    def at_line_start(pos: int) -> bool:
        return pos == 0 or text[pos - 1] == "\n"

    while i < n:
        ch = text[i]
        if in_str:
            if ch == "\\" and i + 1 < n:
                i += 2
                continue
            if ch == '"':
                in_str = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            i += 1
            continue
        if ch == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                i += 1
            continue
        if ch == "/" and i + 1 < n and text[i + 1] == "*":
            i += 2
            while i < n and not (text[i] == "*" and i + 1 < n and text[i + 1] == "/"):
                i += 1
            if i + 1 < n:
                i += 2
            continue
        if brace_depth == 0 and paren_depth == 0 and ch == "#" and at_line_start(i):
            # Flush any text before this directive only if it doesn't look like the middle of a multi-line stmt
            line_end = text.find("\n", i)
            if line_end == -1:
                line_end = n
            else:
                line_end += 1
            if i > seg_start and text[seg_start:i].strip() == "":
                segments.append((text[seg_start:i], False))
                segments.append((text[i:line_end], False))
                seg_start = line_end
            else:
                # Preserve directive inline inside statement if mid-statement, else own non-stmt chunk
                segments.append((text[seg_start:i], False))
                segments.append((text[i:line_end], False))
                seg_start = line_end
            i = line_end
            continue
        if ch == "(":
            paren_depth += 1
        elif ch == ")" and paren_depth > 0:
            paren_depth -= 1
        elif ch == "{":
            brace_depth += 1
            saw_brace_in_stmt = True
        elif ch == "}" and brace_depth > 0:
            brace_depth -= 1
            if brace_depth == 0:
                # Check if function body (not followed by `;`) or block declaration (followed by `;`)
                j = i + 1
                while j < n and text[j] in " \t\r\n":
                    j += 1
                if j >= n or text[j] != ";":
                    segments.append((text[seg_start:i + 1], False))
                    seg_start = i + 1
                    saw_brace_in_stmt = False
        elif ch == ";" and brace_depth == 0 and paren_depth == 0:
            segments.append((text[seg_start:i + 1], not saw_brace_in_stmt))
            # Also attach explicit block if it was a block decl
            if saw_brace_in_stmt:
                segments[-1] = (text[seg_start:i + 1], True)
            seg_start = i + 1
            saw_brace_in_stmt = False
        i += 1

    if seg_start < n:
        segments.append((text[seg_start:n], False))
    return segments


def _split_leading_trivia(stmt: str) -> Tuple[str, str]:
    i = 0
    n = len(stmt)
    while i < n:
        if stmt[i] in " \t\r\n":
            i += 1
        elif stmt[i:i + 2] == "//":
            while i < n and stmt[i] != "\n":
                i += 1
        elif stmt[i:i + 2] == "/*":
            i += 2
            while i < n and stmt[i:i + 2] != "*/":
                i += 1
            if i + 1 < n:
                i += 2
        else:
            break
    return stmt[:i], stmt[i:]


def _find_matching_paren(text: str, open_idx: int) -> int:
    depth = 0
    i = open_idx
    while i < len(text):
        if text[i] == "(":
            depth += 1
        elif text[i] == ")":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


def _strip_layout_prefix(decl: str) -> Tuple[Optional[str], str]:
    if not decl.startswith("layout"):
        return None, decl
    rest = decl[len("layout"):].lstrip()
    if not rest.startswith("("):
        return None, decl
    open_offset = decl.find("(")
    close_offset = _find_matching_paren(decl, open_offset)
    if close_offset == -1:
        return None, decl
    layout_inner = decl[open_offset + 1:close_offset]
    return layout_inner, decl[close_offset + 1:].lstrip()


def _parse_layout_ints(layout_inner: Optional[str]) -> Tuple[Optional[int], Optional[int], Optional[int]]:
    if not layout_inner:
        return None, None, None
    m_set = re.search(r"\bset\s*=\s*([0-9]+)\b", layout_inner)
    m_bind = re.search(r"\bbinding\s*=\s*([0-9]+)\b", layout_inner)
    m_loc = re.search(r"\blocation\s*=\s*([0-9]+)\b", layout_inner)
    return (
        int(m_set.group(1)) if m_set else None,
        int(m_bind.group(1)) if m_bind else None,
        int(m_loc.group(1)) if m_loc else None,
    )


def _is_opaque_type(type_name: str) -> bool:
    return any(type_name.startswith(prefix) for prefix in _OPAQUE_TYPE_PREFIXES) or type_name == "atomic_uint"


def _slots_for_type(type_name: str, array_suffix: str) -> int:
    if type_name in ("mat4", "dmat4", "mat4x4", "mat4x3", "mat4x2"):
        base = 4
    elif type_name in ("mat3", "dmat3", "mat3x3", "mat3x4", "mat3x2"):
        base = 3
    elif type_name in ("mat2", "dmat2", "mat2x2", "mat2x4", "mat2x3"):
        base = 2
    elif type_name in ("dvec3", "dvec4"):
        base = 2
    else:
        base = 1
    count = 1
    for m in re.finditer(r"\[\s*([0-9]+)\s*\]", array_suffix):
        count *= max(1, int(m.group(1)))
    return base * count


def _strip_uniform_initializers(decl_list_text: str) -> List[Tuple[str, str]]:
    """Parses `uFoo[3] = ..., uBar = vec2(1.0, 2.0)` -> [(name, array_suffix), ...]."""
    items: List[str] = []
    cur: List[str] = []
    p_depth = 0
    b_depth = 0
    in_eq = False
    for ch in decl_list_text:
        if ch == "(":
            p_depth += 1
        elif ch == ")" and p_depth > 0:
            p_depth -= 1
        elif ch == "[":
            b_depth += 1
        elif ch == "]" and b_depth > 0:
            b_depth -= 1
        elif ch == "=" and p_depth == 0 and b_depth == 0:
            in_eq = True
            continue
        elif ch == "," and p_depth == 0 and b_depth == 0:
            items.append("".join(cur).strip())
            cur = []
            in_eq = False
            continue
        if not in_eq:
            cur.append(ch)
    if cur:
        items.append("".join(cur).strip())
    result: List[Tuple[str, str]] = []
    for item in items:
        m = re.match(r"^([A-Za-z_]\w*)(.*)$", item.strip(), re.DOTALL)
        if m:
            result.append((m.group(1), m.group(2).strip()))
    return result


def _rewrite_vulkan_glsl(body: str, stage: str) -> str:
    body = _replace_vulkan_builtins(body)
    segments = _split_top_level_segments(body)

    used_bindings: Dict[int, Set[int]] = {0: set(), 1: set(), 2: set(), 3: set()}
    used_in_locs: Set[int] = set()
    used_out_locs: Set[int] = set()

    # Pass 1: record all explicitly reserved bindings and IO locations.
    for seg_text, is_stmt in segments:
        if not is_stmt:
            continue
        _, decl = _split_leading_trivia(seg_text)
        clean_decl = _strip_comments_preserve_newlines(decl).strip()
        layout_inner, after_layout = _strip_layout_prefix(clean_decl)
        s_idx, b_idx, l_idx = _parse_layout_ints(layout_inner)
        if b_idx is not None:
            target_set = s_idx if s_idx is not None else 0
            used_bindings.setdefault(target_set, set()).add(b_idx)
        if l_idx is not None and "{" not in clean_decl:
            # Parse direction & variable type/array
            tokens = re.findall(r"[A-Za-z_]\w*|\[[^\]]*\]|[;,=]", after_layout)
            direction = next((t for t in tokens if t in ("in", "out")), None)
            if direction is not None:
                rem = [t for t in tokens if t not in _NON_TYPE_QUALIFIERS and not t.startswith("[") and t not in (";", ",", "=")]
                if len(rem) >= 2:
                    tname = rem[0]
                    arr_m = re.search(r"((?:\[\s*[0-9]+\s*\])+)", after_layout)
                    slots = _slots_for_type(tname, arr_m.group(1) if arr_m else "")
                    target_set = used_in_locs if direction == "in" else used_out_locs
                    for offset in range(slots):
                        target_set.add(l_idx + offset)

    next_in_loc = 0
    next_out_loc = 0

    def alloc_loc(direction: str, slots: int) -> int:
        nonlocal next_in_loc, next_out_loc
        used = used_in_locs if direction == "in" else used_out_locs
        cand = next_in_loc if direction == "in" else next_out_loc
        while any((cand + off) in used for off in range(slots)):
            cand += 1
        for off in range(slots):
            used.add(cand + off)
        if direction == "in":
            next_in_loc = cand + slots
        else:
            next_out_loc = cand + slots
        return cand

    def alloc_binding(target_set: int, start: int = 0) -> int:
        used = used_bindings.setdefault(target_set, set())
        b = start
        while b in used:
            b += 1
        used.add(b)
        return b

    opaque_set = {"vert": 2, "frag": 1, "comp": 1, "geom": 3}[stage]
    out_chunks: List[str] = []
    ubo_members: List[str] = []
    ubo_emit_chunk_index: Optional[int] = None

    for seg_text, is_stmt in segments:
        if not is_stmt:
            out_chunks.append(seg_text)
            continue

        trivia, decl = _split_leading_trivia(seg_text)
        clean_decl = _strip_comments_preserve_newlines(decl).strip()
        if "{" in clean_decl:
            # struct / buffer / uniform block declaration; keep untouched
            out_chunks.append(seg_text)
            continue

        layout_inner, after_layout = _strip_layout_prefix(clean_decl)
        s_idx, b_idx, l_idx = _parse_layout_ints(layout_inner)

        # Match keywords cleanly before parsing declarator
        head_match = re.match(r"^(.*?)(?=[;,=]|$)", after_layout, re.DOTALL)
        head_clean = head_match.group(1) if head_match else after_layout
        # Split into word tokens cleanly up to first identifier declarator
        raw_words = re.findall(r"[A-Za-z_]\w*", head_clean)

        is_uniform = "uniform" in raw_words
        direction = next((w for w in raw_words if w in ("in", "out")), None) if not is_uniform else None

        if is_uniform and after_layout.endswith(";"):
            # Extract qualifiers + type + rest of statement
            pos = 0
            qualifiers: List[str] = []
            while True:
                m_w = re.match(r"\s*([A-Za-z_]\w*)", after_layout[pos:])
                if not m_w:
                    break
                w = m_w.group(1)
                if w in _NON_TYPE_QUALIFIERS:
                    if w != "uniform":
                        qualifiers.append(w)
                    pos += m_w.end()
                else:
                    break
            m_type = re.match(r"\s*([A-Za-z_]\w*)((?:\s*\[\s*[0-9]+\s*\])*)", after_layout[pos:])
            if m_type:
                type_name = m_type.group(1)
                type_arr = re.sub(r"\s+", "", m_type.group(2) or "")
                decl_body = after_layout[pos + m_type.end():-1].strip()  # without trailing ';'
                if _is_opaque_type(type_name):
                    if b_idx is not None:
                        out_chunks.append(seg_text)
                        continue
                    assigned_set = s_idx if s_idx is not None else opaque_set
                    assigned_b = alloc_binding(assigned_set, 0)
                    new_layout = f"set = {assigned_set}, binding = {assigned_b}"
                    if layout_inner:
                        new_layout = f"{layout_inner}, {new_layout}"
                    rebuilt = f"layout({new_layout}) {after_layout}"
                    out_chunks.append(trivia + rebuilt)
                    continue
                else:
                    # Non-opaque uniform -> pack into stage UBO
                    decl_pairs = _strip_uniform_initializers(decl_body)
                    if decl_pairs:
                        qual_prefix = (" ".join(qualifiers) + " ") if qualifiers else ""
                        for vname, var_arr in decl_pairs:
                            combined_arr = (type_arr + var_arr).strip()
                            ubo_members.append(f"    {qual_prefix}{type_name} {vname}{combined_arr};")
                        if trivia:
                            out_chunks.append(trivia)
                        ubo_emit_chunk_index = len(out_chunks)
                        out_chunks.append("")  # placeholder for UBO emitted at last non-opaque uniform
                        continue

        if direction is not None and after_layout.endswith(";"):
            # Skip qualifier-only declarations like `layout(early_fragment_tests) in;`
            rem_words = [w for w in raw_words if w not in _NON_TYPE_QUALIFIERS]
            if len(rem_words) >= 2 and l_idx is None:
                # Find type & array dimensions
                pos = 0
                while True:
                    m_w = re.match(r"\s*([A-Za-z_]\w*)", after_layout[pos:])
                    if not m_w:
                        break
                    if m_w.group(1) in _NON_TYPE_QUALIFIERS:
                        pos += m_w.end()
                    else:
                        break
                m_type = re.match(r"\s*([A-Za-z_]\w*)", after_layout[pos:])
                tname = m_type.group(1) if m_type else "vec4"
                arr_m = re.search(r"((?:\[\s*[0-9]+\s*\])+)", after_layout[pos + (m_type.end() if m_type else 0):])
                slots = _slots_for_type(tname, arr_m.group(1) if arr_m else "")
                assigned_loc = alloc_loc(direction, slots)
                new_layout = f"location = {assigned_loc}"
                if layout_inner:
                    new_layout = f"{layout_inner}, {new_layout}"
                out_chunks.append(trivia + f"layout({new_layout}) {after_layout}")
                continue

        out_chunks.append(seg_text)

    if ubo_members and ubo_emit_chunk_index is not None:
        base_ubo_binding = {"vert": 8, "frag": 9, "comp": 8, "geom": 10}[stage]
        ubo_binding = alloc_binding(0, base_ubo_binding)
        stage_tag = {"vert": "Vert", "frag": "Frag", "comp": "Comp", "geom": "Geom"}[stage]
        block_text = (
            f"layout(std140, set = 0, binding = {ubo_binding}) uniform AEStageUniforms{stage_tag} {{\n"
            + "\n".join(ubo_members)
            + "\n};\n"
        )
        out_chunks[ubo_emit_chunk_index] = block_text

    return "".join(out_chunks)


def rewrite_for_dialect(
    source: str, stage: str, target: str, defines: Optional[Dict[str, int]] = None
) -> str:
    """Rewrites #version, prunes stage conditionals, and transforms GLSL declarations for target."""
    stage_macro_map = {
        "vert": "VERTEX_SHADER",
        "frag": "FRAGMENT_SHADER",
        "comp": "COMPUTE_SHADER",
        "geom": "GEOMETRY_SHADER",
    }
    stage_define = f"#define {stage_macro_map[stage]} 1\n"

    active_macros: Dict[str, int] = {
        "AE_MOBILE": 0,
        "AE_DEBUG": 0,
        stage_macro_map[stage]: 1,
    }
    if target == "spirv":
        active_macros["AE_VULKAN"] = 1
        active_macros["AE_BACKEND_GL"] = 0
        header = "#version 450\n#define AE_VULKAN 1\n"
    elif target == "gles3":
        active_macros["AE_GL_ES"] = 1
        active_macros["AE_BACKEND_GL"] = 1
        header = "#version 300 es\nprecision highp float;\nprecision highp int;\n"
    else:
        active_macros["AE_BACKEND_GL"] = 1
        header = "#version 430 core\n"

    if defines:
        active_macros.update(defines)

    pruned = _prune_preprocessor(source, active_macros)
    if target == "spirv":
        pruned = _rewrite_vulkan_glsl(pruned, stage)

    return header + stage_define + pruned


def validate_glsl_structure(path: Path, source: str) -> List[str]:
    errors: List[str] = []
    stages = detect_stages(source)
    if not stages:
        errors.append(f"{path.name}: no shader stage detected (VERTEX_SHADER, FRAGMENT_SHADER, or local_size_x)")

    depth = 0
    for lineno, raw in enumerate(source.splitlines(), start=1):
        stripped = raw.strip()
        if re.match(r"^#\s*(if|ifdef|ifndef)\b", stripped):
            depth += 1
        elif re.match(r"^#\s*endif\b", stripped):
            depth -= 1
            if depth < 0:
                errors.append(f"{path.name}:{lineno}: unmatched #endif")
                depth = 0
    if depth != 0:
        errors.append(f"{path.name}: unbalanced preprocessor conditionals ({depth} unclosed)")
    return errors


def find_spirv_compiler() -> Tuple[Optional[str], Optional[str]]:
    glslc = shutil.which("glslc")
    if glslc:
        return ("glslc", glslc)
    glslang = shutil.which("glslangValidator")
    if glslang:
        return ("glslangValidator", glslang)
    return (None, None)


def compile_stage_to_spirv(
    compiler_kind: str, compiler_path: str, glsl_text: str, stage: str, out_spv: Path
) -> Tuple[bool, str]:
    stage_src = out_spv.with_suffix(STAGE_EXTENSIONS[stage])
    stage_src.parent.mkdir(parents=True, exist_ok=True)
    stage_src.write_text(glsl_text, encoding="utf-8")

    if compiler_kind == "glslc":
        cmd = [compiler_path, f"-fshader-stage={stage}", str(stage_src), "-o", str(out_spv)]
    else:
        cmd = [compiler_path, "-V", "-S", stage, str(stage_src), "-o", str(out_spv)]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        return (False, (proc.stdout + "\n" + proc.stderr).strip())
    spirv_val = shutil.which("spirv-val")
    if spirv_val and not os.environ.get("AE_SKIP_SPIRV_VAL"):
        val_proc = subprocess.run([spirv_val, "--target-env", "vulkan1.2", str(out_spv)], capture_output=True, text=True)
        if val_proc.returncode != 0:
            return (False, f"spirv-val failed:\n{(val_proc.stdout + val_proc.stderr).strip()}")
    return (True, "")


def cross_compile_spirv(spv_path: Path, target: str, out_path: Path) -> Tuple[bool, str]:
    spirv_cross = shutil.which("spirv-cross")
    if not spirv_cross:
        return (False, "spirv-cross not found on PATH")
    flag_map = {
        "gles3": ["--es", "--version", "300"],
        "hlsl": ["--hlsl", "--shader-model", "50"],
        "msl": ["--msl"],
        "glsl": ["--version", "430"],
    }
    cmd = [spirv_cross, str(spv_path), *flag_map[target], "--output", str(out_path)]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        return (False, (proc.stdout + "\n" + proc.stderr).strip())
    return (True, "")


def emit_cpp_header(spv_entries: Dict[str, bytes], header_path: Path) -> None:
    lines = [
        "// Copyright (c) 2026 Westward Studio. All Rights Reserved.",
        "// Auto-generated by Engine/Tools/compile_shaders.py.",
        "#pragma once",
        "#include <cstddef>",
        "namespace AE::Render::GeneratedSpirv {",
    ]
    for symbol, data in sorted(spv_entries.items()):
        escaped = "".join(f"\\x{b:02x}" for b in data)
        lines.append(f'inline const char k{symbol}SpirvBytes[] = "{escaped}";')
        lines.append(f"inline constexpr std::size_t k{symbol}SpirvSize = {len(data)}U;")
    lines.append("} // namespace AE::Render::GeneratedSpirv")
    header_path.parent.mkdir(parents=True, exist_ok=True)
    header_path.write_text("\n".join(lines) + "\n", encoding="utf-8")


VARIANT_FLAG_BITS: List[Tuple[str, int]] = [
    ("AE_MOBILE", 1 << 0),
    ("AE_COMPATIBILITY", 1 << 1),
    ("AE_MOBILE_PROFILE", 1 << 2),
    ("AE_EARLY_Z", 1 << 3),
    ("AE_INSTANCED", 1 << 4),
    ("AE_INDIRECT_INSTANCED", 1 << 5),
    ("AE_ALPHA_CUTOUT", 1 << 6),
    ("AE_TM_LEAN", 1 << 7),
    ("AE_WBOIT", 1 << 8),
    ("AE_VFX_VERTEX_FALLBACK", 1 << 9),
    ("AE_VFX_TRANSLUCENT", 1 << 10),
]


def _shader_relevant_mask(source: str) -> int:
    mask = 0
    for name, bit in VARIANT_FLAG_BITS:
        if re.search(rf"\b{name}\b", source):
            mask |= bit
    return mask


def _variant_flag_sets_for_mask(relevant_mask: int) -> List[int]:
    """Enumerates valid active flag masks for the variant bits referenced by a shader."""
    present = [bit for _, bit in VARIANT_FLAG_BITS if (relevant_mask & bit) != 0]
    masks: List[int] = [0]
    for bit in present:
        masks = masks + [m | bit for m in masks]

    compat = 1 << 1
    mob_prof = 1 << 2
    inst = 1 << 4
    ind_inst = 1 << 5
    valid: List[int] = []
    for m in masks:
        # Mutually exclusive instancing modes
        if (m & inst) != 0 and (m & ind_inst) != 0:
            continue
        # Profile selection is either Full, Compatibility, or MobileProfile
        if (m & compat) != 0 and (m & mob_prof) != 0:
            continue
        valid.append(m)
    return sorted(set(valid))


def _defines_from_mask(mask: int) -> Dict[str, int]:
    defs: Dict[str, int] = {"AE_MOBILE": 1 if (mask & (1 << 0)) != 0 else 0}
    for name, bit in VARIANT_FLAG_BITS[1:]:
        if (mask & bit) != 0:
            defs[name] = 1
    return defs


def emit_builtin_registry(shader_dir: Path, header_path: Path, compiler_kind: str, compiler_path: str) -> None:
    import tempfile

    shader_files = sorted(shader_dir.glob("*.glsl"))
    if not shader_files:
        raise RuntimeError(f"No .glsl shaders found in {shader_dir}")

    unique_blobs: Dict[str, Tuple[str, bytes]] = {}  # sha256 -> (symbol, spv_bytes)
    entries: List[Tuple[str, str, int, str, int]] = []  # (filename, stage_enum, mask, blob_sym, size)
    relevant_masks: List[Tuple[str, int]] = []

    with tempfile.TemporaryDirectory(prefix="ae_reg_spv_") as tmp_dir:
        tmp_root = Path(tmp_dir)
        for shader_path in shader_files:
            source = shader_path.read_text(encoding="utf-8")
            stages = detect_stages(source)
            rel_mask = _shader_relevant_mask(source)
            relevant_masks.append((shader_path.name, rel_mask))
            masks = _variant_flag_sets_for_mask(rel_mask)

            for stage in stages:
                stage_enum = {
                    "vert": "ShaderStage::Vertex",
                    "frag": "ShaderStage::Fragment",
                    "comp": "ShaderStage::Compute",
                }[stage]
                for mask in masks:
                    defs = _defines_from_mask(mask)
                    rewritten = rewrite_for_dialect(source, stage, "spirv", defs)
                    spv_path = tmp_root / f"{shader_path.stem}.{stage}.{mask}.spv"
                    ok, err = compile_stage_to_spirv(compiler_kind, compiler_path, rewritten, stage, spv_path)
                    if not ok:
                        raise RuntimeError(
                            f"Failed compiling baked SPIR-V for {shader_path.name} stage={stage} mask=0x{mask:x}:\n{err}"
                        )
                    spv_bytes = spv_path.read_bytes()
                    digest = hashlib.sha256(spv_bytes).hexdigest()
                    if digest not in unique_blobs:
                        sym = f"kBlob_{len(unique_blobs)}_{shader_path.stem}_{stage}"
                        unique_blobs[digest] = (sym, spv_bytes)
                    sym, stored_bytes = unique_blobs[digest]
                    entries.append((shader_path.name, stage_enum, mask, sym, len(stored_bytes)))

    spv_out_dir = header_path.parent / "BakedSpirv"
    spv_out_dir.mkdir(parents=True, exist_ok=True)
    expected_spv_names = {f"{sym}.spv" for sym, _ in unique_blobs.values()}
    for old_spv in spv_out_dir.glob("*.spv"):
        if old_spv.name not in expected_spv_names:
            old_spv.unlink()
    for sym, data in unique_blobs.values():
        (spv_out_dir / f"{sym}.spv").write_bytes(data)

    h_lines: List[str] = [
        "// Copyright (c) 2026 Westward Studio. All Rights Reserved.",
        "// Auto-generated by Engine/Tools/compile_shaders.py --emit-builtin-registry.",
        "// Do not edit manually; regenerate after modifying Engine/Runtime/RHI/Shader/built_in/*.glsl.",
        "#pragma once",
        "",
        "#include <cstdint>",
        "#include <optional>",
        "#include <string_view>",
        "",
        '#include "render_resource_descs.h"',
        "",
        "namespace AE::Render::Shader::Detail::BakedSpirv {",
        "",
    ]
    for name, bit in VARIANT_FLAG_BITS:
        camel = "".join(part.capitalize() for part in name.split("_")[1:])
        h_lines.append(f"inline constexpr std::uint32_t kFlag{camel} = 0x{bit:08x}U;")
    h_lines.extend([
        "",
        "[[nodiscard]] std::optional<std::string_view> Find(",
        "    std::string_view fileName, ShaderStage stage, std::uint32_t rawFlags) noexcept;",
        "",
        "} // namespace AE::Render::Shader::Detail::BakedSpirv",
    ])

    cpp_path = header_path.with_suffix(".cpp")
    c_lines: List[str] = [
        "// Copyright (c) 2026 Westward Studio. All Rights Reserved.",
        "// Auto-generated by Engine/Tools/compile_shaders.py --emit-builtin-registry.",
        "// Do not edit manually; regenerate after modifying Engine/Runtime/RHI/Shader/built_in/*.glsl.",
        "",
        f'#include "{header_path.name}"',
        "",
        "#include <array>",
        "#include <bit>",
        "#include <cstddef>",
        "#include <cstdint>",
        "",
        "namespace AE::Render::Shader::Detail::BakedSpirv {",
        "namespace {",
        "",
        "static_assert(std::endian::native == std::endian::little,",
        '              "SPIR-V uint32 word array assumes little-endian host byte order");',
        "",
    ]

    for sym, _ in unique_blobs.values():
        c_lines.append(f'#include "BakedSpirv/{sym}.inc"')

    c_lines.append("")
    c_lines.append("struct RelevantMaskEntry {")
    c_lines.append("    std::string_view fileName;")
    c_lines.append("    std::uint32_t mask;")
    c_lines.append("};")
    c_lines.append("")
    c_lines.append(f"constexpr std::array<RelevantMaskEntry, {len(relevant_masks)}U> kRelevantMasks{{{{")
    for fname, rel_mask in relevant_masks:
        c_lines.append(f'    {{"{fname}", 0x{rel_mask:08x}U}},')
    c_lines.append("}};")
    c_lines.append("")
    c_lines.append("struct SpirvEntry {")
    c_lines.append("    std::string_view fileName;")
    c_lines.append("    ShaderStage stage;")
    c_lines.append("    std::uint32_t variantMask;")
    c_lines.append("    const std::uint32_t* words;")
    c_lines.append("    std::size_t sizeBytes;")
    c_lines.append("};")
    c_lines.append("")
    c_lines.append(f"constexpr std::array<SpirvEntry, {len(entries)}U> kEntries{{{{")
    for fname, stage_enum, mask, sym, sz in entries:
        c_lines.append(f'    {{"{fname}", {stage_enum}, 0x{mask:08x}U, {sym}, {sz}U}},')
    c_lines.append("}};")
    c_lines.append("")
    c_lines.append("} // namespace")
    c_lines.append("")
    c_lines.append("std::optional<std::string_view> Find(")
    c_lines.append("    const std::string_view fileName, const ShaderStage stage,")
    c_lines.append("    const std::uint32_t rawFlags) noexcept {")
    c_lines.append("    std::uint32_t relevant = 0U;")
    c_lines.append("    bool known = false;")
    c_lines.append("    for (const RelevantMaskEntry& m : kRelevantMasks) {")
    c_lines.append("        if (m.fileName == fileName) {")
    c_lines.append("            relevant = m.mask;")
    c_lines.append("            known = true;")
    c_lines.append("            break;")
    c_lines.append("        }")
    c_lines.append("    }")
    c_lines.append("    if (!known) {")
    c_lines.append("        return std::nullopt;")
    c_lines.append("    }")
    c_lines.append("    const std::uint32_t keyMask = rawFlags & relevant;")
    c_lines.append("    for (const SpirvEntry& entry : kEntries) {")
    c_lines.append("        if (entry.fileName == fileName && entry.stage == stage && entry.variantMask == keyMask) {")
    c_lines.append("            return std::string_view(reinterpret_cast<const char*>(entry.words), entry.sizeBytes);")
    c_lines.append("        }")
    c_lines.append("    }")
    c_lines.append("    return std::nullopt;")
    c_lines.append("}")
    c_lines.append("")
    c_lines.append("} // namespace AE::Render::Shader::Detail::BakedSpirv")

    header_path.parent.mkdir(parents=True, exist_ok=True)
    header_path.write_text("\n".join(h_lines) + "\n", encoding="utf-8")
    cpp_path.write_text("\n".join(c_lines) + "\n", encoding="utf-8")


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="AfterlightEngine single-source shader validator & cross-compiler")
    parser.add_argument("--input-dir", type=Path, default=DEFAULT_SHADER_DIR)
    parser.add_argument("--out-dir", type=Path, default=None)
    parser.add_argument("--target", choices=["spirv", "gles3", "hlsl", "msl", "glsl"], default="spirv")
    parser.add_argument("--validate-sources", action="store_true", help="Validate shader structure without requiring external compilers")
    parser.add_argument("--manifest", type=Path, default=None)
    parser.add_argument("--emit-header", type=Path, default=None)
    parser.add_argument("--emit-builtin-registry", type=Path, default=None)
    args = parser.parse_args(argv)

    shader_files = sorted(args.input_dir.glob("*.glsl"))
    if not shader_files:
        print(f"No .glsl shaders found in {args.input_dir}", file=sys.stderr)
        return 1

    manifest_entries: List[Dict[str, object]] = []
    all_errors: List[str] = []
    compiler_kind, compiler_path = find_spirv_compiler()
    spv_blobs: Dict[str, bytes] = {}

    if args.emit_builtin_registry is not None:
        if compiler_kind is None or compiler_path is None:
            print("[compile_shaders] ERROR: No SPIR-V compiler (glslc or glslangValidator) found on PATH", file=sys.stderr)
            return 1
        emit_builtin_registry(args.input_dir, args.emit_builtin_registry, compiler_kind, compiler_path)
        print(f"[compile_shaders] OK: generated built-in SPIR-V registry at {args.emit_builtin_registry}")
        if args.out_dir is None and args.manifest is None and args.emit_header is None and not args.validate_sources:
            return 0

    for shader_path in shader_files:
        source = shader_path.read_text(encoding="utf-8")
        struct_errors = validate_glsl_structure(shader_path, source)
        all_errors.extend(struct_errors)
        stages = detect_stages(source)
        entry: Dict[str, object] = {
            "name": shader_path.stem,
            "path": shader_path.name,
            "sha256": hashlib.sha256(source.encode("utf-8")).hexdigest(),
            "stages": stages,
        }
        if not args.validate_sources and args.out_dir is not None and not struct_errors:
            if compiler_kind is None or compiler_path is None:
                all_errors.append("No SPIR-V compiler (glslc or glslangValidator) found on PATH")
                break
            for stage in stages:
                rewritten = rewrite_for_dialect(source, stage, "spirv")
                spv_path = args.out_dir / f"{shader_path.stem}.{stage}.spv"
                ok, err = compile_stage_to_spirv(compiler_kind, compiler_path, rewritten, stage, spv_path)
                if not ok:
                    all_errors.append(f"{shader_path.name} ({stage}): {err}")
                    continue
                spv_blobs[f"{shader_path.stem}_{stage}"] = spv_path.read_bytes()
                if args.target != "spirv":
                    x_out = args.out_dir / f"{shader_path.stem}.{stage}.{args.target}"
                    ok_x, err_x = cross_compile_spirv(spv_path, args.target, x_out)
                    if not ok_x:
                        all_errors.append(f"{shader_path.name} ({stage}->{args.target}): {err_x}")
        manifest_entries.append(entry)

    if args.manifest is not None:
        args.manifest.parent.mkdir(parents=True, exist_ok=True)
        args.manifest.write_text(json.dumps({"shaders": manifest_entries}, indent=2) + "\n", encoding="utf-8")

    if args.emit_header is not None and spv_blobs:
        emit_cpp_header(spv_blobs, args.emit_header)

    if all_errors:
        for err in all_errors:
            print(f"[compile_shaders] ERROR: {err}", file=sys.stderr)
        return 1

    print(f"[compile_shaders] OK: processed {len(shader_files)} shader(s)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
