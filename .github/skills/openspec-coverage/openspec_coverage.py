#!/usr/bin/env python3
"""
Openspec Coverage Checker

Scans the repo for Openspec compliance and generates a coverage report based on the openspec-coverage skill.
"""

import os
import re
import argparse
from collections import defaultdict

CODE_DIRS = ["src", "include", "test", "plugin", "powercontroller", "Tests" ]
SPEC_DIR = os.path.join("openspec", "specs")
# Archived change specs (completed proposals) are included in coverage.
# Pending proposals under openspec/changes/ (non-archived) are excluded.
ARCHIVE_SPEC_GLOB = os.path.join("openspec", "changes", "archive")

# Core required sections — mapped to the actual ## headings used in the spec template.
# The template uses # [Title] (H1), ## Overview, ## Description, ## Requirements.
REQUIRED_SECTION_KEYS = ["overview", "description", "requirements"]


# ---------------------------------------------------------------------------
# File discovery
# ---------------------------------------------------------------------------

def find_code_files():
    files = []
    for code_dir in CODE_DIRS:
        for root, _, filenames in os.walk(code_dir):
            for f in filenames:
                if f.endswith((".cpp", ".h", ".hpp", ".c", ".cc")):
                    files.append(os.path.join(root, f))
    return files


def find_spec_files(exclude_path=None):
    """Find all spec markdown files.

    Scans two locations:
    - ``openspec/specs/``                          — canonical specs
    - ``openspec/changes/archive/<change>/specs/`` — specs from completed/archived proposals

    Only the ``specs/`` subdirectory inside each archived change is scanned.
    Proposal, design, and task documents at the archive root are excluded.
    Pending proposals under ``openspec/changes/`` (non-archived) are also excluded.
    """
    specs = {}
    excluded_path = os.path.abspath(exclude_path) if exclude_path else None

    def _scan(directory):
        for root, _, filenames in os.walk(directory):
            for f in filenames:
                if f.endswith(".md") and f != "spec_coverage.md":
                    path = os.path.join(root, f)
                    if excluded_path and os.path.abspath(path) == excluded_path:
                        continue
                    rel = os.path.relpath(path)
                    specs[rel] = os.path.join(root, f)

    # Canonical specs
    _scan(SPEC_DIR)

    # Archived change specs — only the specs/ subdirectory within each archive entry
    if os.path.isdir(ARCHIVE_SPEC_GLOB):
        for change_name in os.listdir(ARCHIVE_SPEC_GLOB):
            archive_specs_dir = os.path.join(ARCHIVE_SPEC_GLOB, change_name, "specs")
            if os.path.isdir(archive_specs_dir):
                _scan(archive_specs_dir)

    return specs


# ---------------------------------------------------------------------------
# Spec section parsing
# ---------------------------------------------------------------------------

def _normalize_heading(heading_text):
    """Normalize a markdown heading to a stable dict key.

    Examples:
      'Overview'                       -> 'overview'
      'Architecture / Design'          -> 'architecture_design'
      'Versioning & Compatibility'     -> 'versioning_compatibility'
      'Conformance Testing & Validation' -> 'conformance_testing_validation'
    """
    heading_text = re.sub(r"\s*\(if applicable\)\s*$", "", heading_text.strip(), flags=re.IGNORECASE)
    key = heading_text.lower()
    key = re.sub(r'[^a-z0-9]+', '_', key).strip('_')
    return key


def parse_spec_sections(spec_path):
    """Parse a spec file into a dict of {section_key: content_string}.

    The H1 title is stored under the key 'title'.
    Each ## heading is stored under its normalized key.
    """
    sections = {}
    try:
        with open(spec_path, encoding="utf-8", errors="ignore") as f:
            content = f.read()
    except Exception:
        return sections

    current_key = None
    current_lines = []

    for line in content.split('\n'):
        h1 = re.match(r'^#\s+(.+)', line)
        h2 = re.match(r'^##\s+(.+)', line)

        if h1 and not h2:
            if current_key is not None:
                sections[current_key] = '\n'.join(current_lines).strip()
            current_key = 'title'
            current_lines = [h1.group(1).strip()]
        elif h2:
            if current_key is not None:
                sections[current_key] = '\n'.join(current_lines).strip()
            current_key = _normalize_heading(h2.group(1))
            current_lines = []
        else:
            if current_key is not None:
                current_lines.append(line)

    if current_key is not None:
        sections[current_key] = '\n'.join(current_lines).strip()

    return sections


def section_has_content(text):
    """Return True if the section has substantive content.

    A section whose only content is a '_Not applicable_' note is treated as
    empty for scoring purposes.
    """
    if not text or not text.strip():
        return False
    # Remove markdown separators and blank lines to get real content
    cleaned = re.sub(r'^[\-—*_\s]+$', '', text.strip(), flags=re.MULTILINE).strip()
    if not cleaned:
        return False
    # If the section is effectively just a "not applicable" note, treat as empty
    if re.search(r'not\s+applicable', cleaned, re.IGNORECASE):
        # Remove the entire line(s) containing "not applicable"
        stripped = re.sub(r'[^\n]*not\s+applicable[^\n]*\n?', '', cleaned, flags=re.IGNORECASE).strip()
        if len(stripped) < 50:
            return False
    return True


def has_keywords(text, patterns):
    """Return True if text matches any of the given regex patterns."""
    for p in patterns:
        if re.search(p, text, re.IGNORECASE):
            return True
    return False


# ---------------------------------------------------------------------------
# Covered Code parsing (spec-driven)
# ---------------------------------------------------------------------------

def parse_covered_code_section(spec_path):
    """Parse the '## Covered Code' section. Returns {filepath: set(methods)}.

    File entries must look like a path — they contain '/' or '.' (e.g.
    'src/foo.h', 'include/bar/baz.h').  This prevents method names that
    contain '::' (e.g. 'IGateway::connect') from being mistaken for file
    entries, which happened because '::' contains ':'.
    """
    covered = defaultdict(set)
    in_section = False
    current_file = None
    # A valid file path entry: must contain at least one '/' or a '.' before ':'
    file_entry_pattern = re.compile(r'^-\s+`?([\w/\\][^`]*[/\\.][^`]*)`?:\s*$')
    with open(spec_path, encoding="utf-8", errors="ignore") as f:
        for line in f:
            stripped = line.strip()
            if re.match(r'^##\s+covered\s+code', stripped, re.IGNORECASE):
                in_section = True
                continue
            if in_section:
                if stripped.startswith("##"):
                    break
                file_match = file_entry_pattern.match(stripped)
                if file_match:
                    current_file = file_match.group(1).strip()
                    continue
                method_match = re.match(r'\s*-\s*`?([\w:~]+)`?', line)
                if current_file and method_match:
                    covered[current_file].add(method_match.group(1))
    return covered


def scan_all_specs_for_coverage(spec_files):
    """Primary source: scan all spec '## Covered Code' sections."""
    coverage = defaultdict(set)
    for spec_path in spec_files.values():
        for f, methods in parse_covered_code_section(spec_path).items():
            coverage[f].update(methods)
    return coverage


def scan_code_for_spec_comments(code_files):
    """Supplementary source: scan code files for '// Spec: <spec_name>' comments.

    Returns a set of (file_path, method_name) pairs that are attributed to at
    least one spec via an inline comment.  The comment may appear anywhere
    inside the same file as the method — we attribute every method in the file
    to the spec when a comment is found, since comment placement varies widely.
    """
    spec_comment_pattern = re.compile(
        r'//\s*[Ss]pec:\s*([\w\-./]+)', re.IGNORECASE
    )
    files_with_spec_comment = set()
    for file_path in code_files:
        try:
            with open(file_path, encoding="utf-8", errors="ignore") as f:
                for line in f:
                    if spec_comment_pattern.search(line):
                        files_with_spec_comment.add(file_path)
                        break
        except Exception:
            pass
    return files_with_spec_comment


# ---------------------------------------------------------------------------
# Code method extraction
# ---------------------------------------------------------------------------

_NON_FUNCTION_KEYWORDS = {
    "if", "for", "while", "switch", "catch", "return", "sizeof", "decltype", "else",
    "do", "throw", "new", "delete", "defined", "alignof", "static_assert", "typeof",
    "__attribute__", "noexcept", "requires", "try",
}


def _blank_comments_and_literals(text):
    """Replace comments, string/char literals and preprocessor lines with blanks.

    Newlines are kept so that the result has the same line structure as the input.
    """
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            while i < n and text[i] != "\n":
                i += 1
        elif c == "/" and nxt == "*":
            end = text.find("*/", i + 2)
            end = n if end == -1 else end + 2
            out.append("\n" * text.count("\n", i, end))
            i = end
        elif c == "R" and nxt == '"' and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")):
            m = re.compile(r'R"([^()\\\s]{0,16})\(').match(text, i)
            end = text.find(")" + m.group(1) + '"', m.end()) if m else -1
            if end == -1:
                out.append(c)
                i += 1
            else:
                end += len(m.group(1)) + 2
                out.append('""' + "\n" * text.count("\n", i, end))
                i = end
        elif c == '"' or (c == "'" and not (i > 0 and text[i - 1].isalnum())):
            quote = c
            i += 1
            while i < n and text[i] != quote and text[i] != "\n":
                i += 2 if text[i] == "\\" else 1
            i += 1
            out.append(quote + quote)
        else:
            out.append(c)
            i += 1
    stripped = "".join(out)

    # Drop preprocessor directives (including backslash continuations)
    lines = stripped.split("\n")
    result = []
    continued = False
    for line in lines:
        if continued or line.lstrip().startswith("#"):
            continued = line.rstrip().endswith("\\")
            result.append("")
        else:
            result.append(line)
    return "\n".join(result)


def _remove_balanced(text, open_ch, close_ch, start_pattern):
    """Remove every `start_pattern` match, plus an optional balanced open_ch..close_ch group after it."""
    regex = re.compile(start_pattern)
    out = []
    pos = 0
    while True:
        m = regex.search(text, pos)
        if not m:
            out.append(text[pos:])
            break
        out.append(text[pos:m.start()])
        j = m.end()
        k = j
        while k < len(text) and text[k] in " \t\r\n":
            k += 1
        if k < len(text) and text[k] == open_ch:
            depth = 0
            while k < len(text):
                if text[k] == open_ch:
                    depth += 1
                elif text[k] == close_ch:
                    depth -= 1
                    if depth == 0:
                        k += 1
                        break
                k += 1
            j = k
        out.append(" ")
        pos = j
    return "".join(out)


def _clean_head(head):
    """Reduce a declaration head to what is needed to recognise it.

    Removes access specifiers, template<...> prefixes and ALL_CAPS macros
    (e.g. EXTERNAL, BEGIN_INTERFACE_MAP(...), TEST_F(...)).
    """
    head = re.sub(r"\b(?:public|private|protected)\s*:(?!:)", " ", head)
    head = _remove_balanced(head, "<", ">", r"\btemplate\b")
    head = _remove_balanced(head, "(", ")", r"\b[A-Z][A-Z0-9_]+\b")
    return head.strip()


def _function_name(head):
    """Return the function name defined by a cleaned head, or None if it is not a function."""
    op = re.search(
        r"((?:[A-Za-z_]\w*(?:<[^<>]*>)?\s*::\s*)*)operator\s*(\(\s*\)|\[\s*\]|[^\s\w()]+|[A-Za-z_][\w\s:*&<>]*?)\s*\(",
        head,
    )
    if op:
        return re.sub(r"\s+", "", op.group(1)) + "operator" + re.sub(r"\s+", "", op.group(2))

    paren = angle = 0
    for k, ch in enumerate(head):
        if ch == "(" and paren == 0 and angle == 0:
            break
        if ch == "(":
            paren += 1
        elif ch == ")":
            paren -= 1
        elif paren == 0 and ch == "<":
            angle += 1
        elif paren == 0 and ch == ">" and angle > 0 and head[k - 1] != "-":
            angle -= 1
    else:
        return None

    before = head[:k].rstrip()
    if "=" in before:
        return None  # variable initialised by a call or lambda
    m = re.search(r"((?:[A-Za-z_]\w*(?:<[^<>]*>)?\s*::\s*)*~?[A-Za-z_]\w*)$", before)
    if not m:
        return None  # e.g. lambda: `[](...) {`
    name = re.sub(r"\s+", "", m.group(1))
    if name.split("::")[-1] in _NON_FUNCTION_KEYWORDS:
        return None
    return name


def _is_member_brace_init(head):
    """True when `{` follows a constructor initializer-list entry, e.g. `Foo::Foo() : _a{1}`."""
    depth = 0
    seen_params = False
    for k, ch in enumerate(head):
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            seen_params = seen_params or depth == 0
        elif ch == ":" and seen_params and depth == 0 and head[k - 1:k + 1] != "::" and head[k:k + 2] != "::":
            tail = head.rstrip()
            return bool(tail) and (tail[-1].isalnum() or tail[-1] in "_>")
    return False


def _skip_braces(text, i):
    """Return the index of the `}` matching the `{` at text[i] (or the last index if unbalanced)."""
    depth = 0
    n = len(text)
    while i < n:
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return n - 1


def _scan_source(text):
    """Return (methods, classes) defined in C/C++ source text.

    `methods` are function names that have a body; `classes` are class/struct/union
    names that have a body.

    Only namespace/class scope is searched; function bodies are skipped entirely, so
    control-flow blocks, lambdas and constructor initializer-list entries are never
    mistaken for methods. Constructors, destructors, operators and multi-line
    signatures are recognised.
    """
    text = _blank_comments_and_literals(text)
    methods = set()
    classes = set()
    containers = 0
    start = 0
    paren = 0
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "(":
            paren += 1
        elif c == ")":
            paren = max(paren - 1, 0)
        elif paren:
            pass  # `;` or `{` inside parentheses do not delimit declarations
        elif c == ";":
            start = i + 1
        elif c == "}":
            containers = max(containers - 1, 0)
            start = i + 1
        elif c == "{":
            head = _clean_head(text[start:i])
            if re.search(r"\bnamespace\b", head) and "(" not in head or re.search(r'\bextern\s*""\s*$', head):
                containers += 1
                start = i + 1
            elif re.search(r"\benum\b", head) and "(" not in head:
                i = _skip_braces(text, i)
                start = i + 1
            elif "(" not in head and re.search(r"\b(?:class|struct|union)\b", head):
                cls = re.search(r"\b(?:class|struct|union)\s+([A-Za-z_]\w*)", head)
                if cls:
                    classes.add(cls.group(1))
                containers += 1
                start = i + 1
            else:
                name = _function_name(head)
                if name and _is_member_brace_init(head):
                    i = _skip_braces(text, i)  # initializer-list entry, keep reading the head
                else:
                    if name:
                        methods.add(name)
                    i = _skip_braces(text, i)
                    start = i + 1
        i += 1
    return methods, classes


def extract_methods_from_text(text):
    """Return the set of function names defined (with a body) in C/C++ source text."""
    return _scan_source(text)[0]


def extract_methods_from_code(file_path):
    try:
        with open(file_path, encoding="utf-8", errors="ignore") as f:
            return extract_methods_from_text(f.read())
    except Exception:
        return set()


def extract_classes_from_code(file_path):
    try:
        with open(file_path, encoding="utf-8", errors="ignore") as f:
            return _scan_source(f.read())[1]
    except Exception:
        return set()


# ---------------------------------------------------------------------------
# Spec completeness scoring (part of Code-to-Spec 40%)
# ---------------------------------------------------------------------------

def score_spec_completeness(spec_files):
    """Check each spec for the 3 required sections (overview / description / requirements).

    Returns (complete_count, total_count, per_spec_details).
    """
    complete = 0
    details = []
    for name, path in spec_files.items():
        sections = parse_spec_sections(path)
        has = {k: section_has_content(sections.get(k, "")) for k in REQUIRED_SECTION_KEYS}
        all_present = all(has.values())
        if all_present:
            complete += 1
        details.append((name, has, all_present))
    return complete, len(spec_files), details


# ---------------------------------------------------------------------------
# Per-category scoring helpers
# ---------------------------------------------------------------------------

def _collect_section_content(all_sections_by_spec, *keys):
    """Concatenate content for the given section keys across all specs."""
    content = ""
    for spec_sections in all_sections_by_spec.values():
        for key in keys:
            val = spec_sections.get(key, "")
            if section_has_content(val):
                content += "\n" + val
    return content


_TEST_DIR_NAMES = {"test", "tests", "l1tests", "l2tests"}

# Words that document a relationship between two components on the same line.
_RELATIONSHIP_CUES = re.compile(
    r"->|-->|=>|<-|\u2192|\u2190|"
    r"\b(?:uses?|calls?|invokes?|depends?|delegat\w*|owns?|notif\w*|creates?|wraps?|"
    r"implements?|registers?|coordinat\w*|drives?|forwards?|communicat\w*|manages?|"
    r"controls?|triggers?|consumes?|produces?|configures?)\b",
    re.IGNORECASE,
)


def _is_test_path(path):
    return any(part.lower() in _TEST_DIR_NAMES for part in re.split(r"[\\/]", path))


def derive_components(code_files, spec_coverage):
    """Return {component_name: set(file_paths)} derived from this repository.

    Components are the classes/structs defined in non-test code, plus the
    `Class::method` qualifiers used in specs' Covered Code mappings. A component is
    associated with the files that define it, the files that implement its methods
    (Covered Code) and the source files named after it.
    """
    components = defaultdict(set)

    for f in code_files:
        if _is_test_path(f):
            continue
        for cls in extract_classes_from_code(f):
            components[cls].add(f)

    for f, methods in spec_coverage.items():
        for m in methods:
            if "::" in m:
                qualifier = m.rsplit("::", 1)[0].split("::")[-1]
                if qualifier:
                    components[qualifier].add(f)

    for f in code_files:
        stem = os.path.splitext(os.path.basename(f))[0]
        if stem in components and not _is_test_path(f):
            components[stem].add(f)

    return {name: files for name, files in components.items() if len(name) >= 3}


_SOURCE_PATH_PATTERN = re.compile(r"[\w./\\-]+\.(?:cpp|cc|c|hpp|h)\b")


def _mentions(text, name):
    return re.search(r"\b" + re.escape(name) + r"\b", text) is not None


def _path_belongs_to(path, files):
    path = path.replace("\\", "/")
    for f in files:
        f = f.replace("\\", "/")
        if f.endswith(path) or os.path.basename(f) == os.path.basename(path):
            return True
    return False


def score_component_mapping(content, components):
    """Component/Module Mapping (2 points), based on this repository's own components.

    1 point  - at least two distinct repository components are named in the architecture content.
    1 point  - at least one documented relationship: a line that ties a component to a source
               file that implements it, or two components joined by a relationship cue
               (an arrow, or verbs such as uses/calls/owns/notifies).

    File paths are not counted as component mentions, so `Foo -> plugin/Bar.cpp` names only Foo.
    """
    if not components:
        return 0

    prose = _SOURCE_PATH_PATTERN.sub(" ", content)
    named = {name for name in components if _mentions(prose, name)}
    points = 1 if len(named) >= 2 else 0

    for line in content.splitlines():
        line_prose = _SOURCE_PATH_PATTERN.sub(" ", line)
        in_line = [name for name in named if _mentions(line_prose, name)]
        if not in_line:
            continue
        paths = _SOURCE_PATH_PATTERN.findall(line)
        mapped_to_code = any(_path_belongs_to(p, components[name]) for name in in_line for p in paths)
        linked = len(in_line) >= 2 and _RELATIONSHIP_CUES.search(line_prose) is not None
        if mapped_to_code or linked:
            return points + 1
    return points


def score_architecture_hla(all_sections_by_spec, components=None):
    """Architecture HLA Specification (10%)

    1. Presence of HLA Spec         (3%)
    2. Clarity of Architecture      (3%) — diagrams, ascii art, layered descriptions
    3. Component/Module Mapping     (2%) — repository components named and related (see score_component_mapping)
    4. Traceability to Code         (2%) — explicit file-path references

    `components` is the {name: files} mapping from derive_components().
    """
    content = _collect_section_content(
        all_sections_by_spec,
        "architecture_design", "architecture"
    )
    if not content.strip():
        return 0, {"presence": 0, "diagrams": 0, "mapping": 0, "traceability": 0}

    scores = {
        "presence": 3,
        "diagrams": 3 if has_keywords(content, [
            r"─|│|┌|└|sketch|diagram|layer|component|module|high.level|architectural"
        ]) else 0,
        "mapping": score_component_mapping(content, components or {}),
        "traceability": 2 if has_keywords(content, [
            r"src/|include/|\.cpp\b|\.h\b|transport\.h|gateway\.h|helpers_impl"
        ]) else 0,
    }
    return sum(scores.values()), scores


def score_performance(all_sections_by_spec):
    """Performance Specification (10%)

    1. Presence of Performance Spec  (3%)
    2. Defined Performance Metrics   (3%) — latency, throughput, measurable criteria
    3. Test Coverage for Performance (2%) — tests or benchmarks referenced
    4. Results & Validation          (2%) — targets, goals, or results documented
    """
    content = _collect_section_content(all_sections_by_spec, "performance")
    if not content.strip():
        return 0, {"presence": 0, "metrics": 0, "tests": 0, "results": 0}

    scores = {
        "presence": 3,
        "metrics": 3 if has_keywords(content, [
            r"latency|throughput|bandwidth|cpu|memory|ms\b|benchmark|performance\s+criteria|minimize|maximize"
        ]) else 0,
        "tests": 2 if has_keywords(content, [
            r"\btest\b|benchmark|measure|profil|automat"
        ]) else 0,
        "results": 2 if has_keywords(content, [
            r"result|target|goal|objective|pass|fail|actual"
        ]) else 0,
    }
    return sum(scores.values()), scores


def score_external_interfaces(all_sections_by_spec):
    """External Interface Specification (10%)

    1. Presence of Interface Spec  (3%)
    2. Defined Inputs/Outputs      (3%) — method signatures, parameters, types
    3. Documentation Completeness  (2%) — multiple interfaces documented
    4. Validation/Examples         (2%) — usage examples or code snippets
    """
    content = _collect_section_content(
        all_sections_by_spec,
        "external_interfaces", "external_interface"
    )
    if not content.strip():
        return 0, {"presence": 0, "io": 0, "documentation": 0, "validation": 0}

    scores = {
        "presence": 3,
        "io": 3 if has_keywords(content, [
            r"parameter|return|argument|signature|result|callback|input|output|type"
        ]) else 0,
        "documentation": 2 if has_keywords(content, [
            r"IHelper|IGateway|SubscriptionManager|json_types|interface|function|method|\.h\b"
        ]) else 0,
        "validation": 2 if has_keywords(content, [
            r"example|usage|sample|pattern|```|how\s+to"
        ]) else 0,
    }
    return sum(scores.values()), scores


def score_security(all_sections_by_spec):
    """Security Specification (10%)

    1. Presence of Security Spec  (3%)
    2. Threat Model/Analysis      (3%) — threats, auth, vulnerability mentions
    3. Security Requirements      (2%) — must/shall/tls/token/credential
    4. Validation/Testing         (2%) — security tests or audits
    """
    content = _collect_section_content(all_sections_by_spec, "security")
    if not content.strip():
        return 0, {"presence": 0, "threat_model": 0, "requirements": 0, "validation": 0}

    scores = {
        "presence": 3,
        "threat_model": 3 if has_keywords(content, [
            r"threat|attack|vulnerab|risk|trust|authenticat|authorizat|tls|token|credential"
        ]) else 0,
        "requirements": 2 if has_keywords(content, [
            r"\bmust\b|\bshall\b|\brequire\b|tls|token|credential|encrypt|server.level"
        ]) else 0,
        "validation": 2 if has_keywords(content, [
            r"\btest\b|audit|scan|penetrat|validat|verify"
        ]) else 0,
    }
    return sum(scores.values()), scores


def score_versioning(all_sections_by_spec):
    """Versioning & Compatibility Specification (10%)

    1. Presence of Versioning Spec       (3%)
    2. Versioning Scheme Defined         (3%) — semver, rpcv, version numbers
    3. Backward/Forward Compatibility    (2%) — compat guarantees documented
    4. Migration/Upgrade Path            (2%) — migration or legacy handling
    """
    content = _collect_section_content(
        all_sections_by_spec,
        "versioning_compatibility", "versioning"
    )
    if not content.strip():
        return 0, {"presence": 0, "scheme": 0, "compatibility": 0, "migration": 0}

    scores = {
        "presence": 3,
        "scheme": 3 if has_keywords(content, [
            r"semver|major|minor|patch|rpcv|version\s+\d|protocol\s+version|negotiate|url\s+param"
        ]) else 0,
        "compatibility": 2 if has_keywords(content, [
            r"backward|forward|compat|break|deprecat|legacy"
        ]) else 0,
        "migration": 2 if has_keywords(content, [
            r"migrat|upgrad|transition|legacy|change"
        ]) else 0,
    }
    return sum(scores.values()), scores


def score_conformance(all_sections_by_spec):
    """Conformance Testing Automation and Validation (10%)

    1. Presence of Conformance Tests (3%)
    2. Test Coverage                 (3%) — tests, CI, suites referenced
    3. Test Documentation            (2%) — how to run / interpret
    4. Validation Results            (2%) — results tracked
    """
    content = _collect_section_content(
        all_sections_by_spec,
        "conformance_testing_validation", "conformance_testing___validation", "conformance"
    )
    if not content.strip():
        return 0, {"presence": 0, "tests": 0, "documentation": 0, "results": 0}

    scores = {
        "presence": 3,
        "tests": 3 if has_keywords(content, [
            r"\btest\b|ci\b|pipeline|automat|suite|cross.language|conformance\s+test"
        ]) else 0,
        "documentation": 2 if has_keywords(content, [
            r"document|how\s+to|run|interpret|report|json.valid|protocol\s+complian"
        ]) else 0,
        "results": 2 if has_keywords(content, [
            r"result|track|pass|fail|coverage|\bCI\b"
        ]) else 0,
    }
    return sum(scores.values()), scores


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

def main(output_path="spec_coverage.md"):
    code_files = find_code_files()
    spec_files = find_spec_files(exclude_path=output_path)

    # Primary coverage source: ## Covered Code sections in specs
    spec_coverage = scan_all_specs_for_coverage(spec_files)

    # Supplementary coverage source: // Spec: comments in code files
    files_with_spec_comment = scan_code_for_spec_comments(code_files)

    # Parse all spec sections up front
    all_sections_by_spec = {name: parse_spec_sections(path) for name, path in spec_files.items()}

    # --- Code to Spec Coverage (40%) ---
    code_methods = {f: extract_methods_from_code(f) for f in code_files}
    total_methods = sum(len(m) for m in code_methods.values())

    covered_methods = 0
    orphaned_methods = []
    comment_boost = 0  # methods additionally covered via // Spec: comments
    for f, methods in code_methods.items():
        covered_by_spec = spec_coverage.get(f, set())
        # Build a set of unqualified names from spec entries (e.g. "Transport::disconnect" -> "disconnect")
        unqualified_spec = {m.split("::")[-1] for m in covered_by_spec}
        file_has_comment = f in files_with_spec_comment
        for m in methods:
            if m in covered_by_spec or m in unqualified_spec:
                # Covered by primary source (Covered Code section)
                covered_methods += 1
            elif file_has_comment:
                # Covered by supplementary source (// Spec: comment in file)
                covered_methods += 1
                comment_boost += 1
            else:
                orphaned_methods.append((f, m))

    ref_coverage    = (covered_methods / total_methods) * 20 if total_methods else 0
    spec_existence  = 10 if spec_files else 0

    complete_count, total_specs, completeness_details = score_spec_completeness(spec_files)
    spec_completeness = (complete_count / total_specs) * 5 if total_specs else 0

    no_orphaned_code = (1 - len(orphaned_methods) / total_methods) * 5 if total_methods else 0
    code_to_spec_score = ref_coverage + spec_existence + spec_completeness + no_orphaned_code

    # --- Other categories ---
    components = derive_components(code_files, spec_coverage)
    architecture_hla_score, arch_det    = score_architecture_hla(all_sections_by_spec, components)
    performance_score,      perf_det    = score_performance(all_sections_by_spec)
    external_interface_score, ei_det    = score_external_interfaces(all_sections_by_spec)
    security_score,         sec_det     = score_security(all_sections_by_spec)
    versioning_score,       ver_det     = score_versioning(all_sections_by_spec)
    conformance_score,      conf_det    = score_conformance(all_sections_by_spec)

    total_score = (
        code_to_spec_score + architecture_hla_score + performance_score
        + external_interface_score + security_score + versioning_score + conformance_score
    )

    # --- Build report ---
    R = []
    R.append("# Openspec Coverage Report")
    R.append("")
    R.append(f"**Total Score: {total_score:.2f} / 100**")
    R.append("")
    R.append("---")
    R.append("")

    # Code to Spec
    spec_driven  = covered_methods - comment_boost
    comment_only = comment_boost
    R.append(f"## Code to Spec Coverage: {code_to_spec_score:.2f} / 40")
    R.append(f"  - Reference Coverage:  {ref_coverage:.2f} / 20")
    R.append(f"    - Covered via spec 'Covered Code' sections: {spec_driven} method(s)")
    R.append(f"    - Additionally covered via '// Spec:' comments: {comment_only} method(s)")
    R.append(f"  - Spec Existence:      {spec_existence:.2f} / 10")
    R.append(f"  - Spec Completeness:   {spec_completeness:.2f} / 5  ({complete_count}/{total_specs} specs have all required sections)")
    R.append(f"  - No Orphaned Code:    {no_orphaned_code:.2f} / 5")
    R.append("")

    R.append("### Spec Completeness Detail")
    for name, has, ok in completeness_details:
        status = "✓" if ok else "✗"
        missing = [k for k in REQUIRED_SECTION_KEYS if not has[k]]
        detail = f"missing: {', '.join(missing)}" if missing else "all required sections present"
        R.append(f"  - {status} `{name}`: {detail}")
    R.append("")

    # Architecture HLA
    R.append(f"## Architecture HLA Specification: {architecture_hla_score} / 10")
    R.append(f"  - Presence of HLA Spec:             {arch_det['presence']} / 3")
    R.append(f"  - Clarity of Architecture Diagrams: {arch_det['diagrams']} / 3")
    R.append(f"  - Component/Module Mapping:         {arch_det['mapping']} / 2")
    R.append(f"  - Traceability to Code:             {arch_det['traceability']} / 2")
    R.append("")

    # Performance
    R.append(f"## Performance Specification: {performance_score} / 10")
    R.append(f"  - Presence of Performance Spec:  {perf_det['presence']} / 3")
    R.append(f"  - Defined Performance Metrics:   {perf_det['metrics']} / 3")
    R.append(f"  - Test Coverage for Performance: {perf_det['tests']} / 2")
    R.append(f"  - Results & Validation:          {perf_det['results']} / 2")
    R.append("")

    # External Interfaces
    R.append(f"## External Interface Specification: {external_interface_score} / 10")
    R.append(f"  - Presence of Interface Spec:  {ei_det['presence']} / 3")
    R.append(f"  - Defined Inputs/Outputs:      {ei_det['io']} / 3")
    R.append(f"  - Documentation Completeness:  {ei_det['documentation']} / 2")
    R.append(f"  - Validation/Examples:         {ei_det['validation']} / 2")
    R.append("")

    # Security
    R.append(f"## Security Specification: {security_score} / 10")
    R.append(f"  - Presence of Security Spec: {sec_det['presence']} / 3")
    R.append(f"  - Threat Model/Analysis:     {sec_det['threat_model']} / 3")
    R.append(f"  - Security Requirements:     {sec_det['requirements']} / 2")
    R.append(f"  - Validation/Testing:        {sec_det['validation']} / 2")
    R.append("")

    # Versioning
    R.append(f"## Versioning & Compatibility: {versioning_score} / 10")
    R.append(f"  - Presence of Versioning Spec:    {ver_det['presence']} / 3")
    R.append(f"  - Versioning Scheme Defined:      {ver_det['scheme']} / 3")
    R.append(f"  - Backward/Forward Compatibility: {ver_det['compatibility']} / 2")
    R.append(f"  - Migration/Upgrade Path:         {ver_det['migration']} / 2")
    R.append("")

    # Conformance
    R.append(f"## Conformance Testing Automation and Validation: {conformance_score} / 10")
    R.append(f"  - Presence of Conformance Tests: {conf_det['presence']} / 3")
    R.append(f"  - Test Coverage:                 {conf_det['tests']} / 3")
    R.append(f"  - Test Documentation:            {conf_det['documentation']} / 2")
    R.append(f"  - Validation Results:            {conf_det['results']} / 2")
    R.append("")
    R.append("---")
    R.append("")

    # Orphaned methods
    R.append(f"## Orphaned Code Methods (not covered by any spec) — {len(orphaned_methods)} total")
    for f, m in orphaned_methods:
        R.append(f"- `{f}`: `{m}`")

    for line in R:
        print(line)

    output_dir = os.path.dirname(output_path)
    if output_dir:
        os.makedirs(output_dir, exist_ok=True)
    with open(output_path, "w", encoding="utf-8") as mdfile:
        for line in R:
            mdfile.write(line + "\n")

    print(f"\nReport written to {output_path}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Generate an OpenSpec coverage report.")
    parser.add_argument(
        "--output",
        default="spec_coverage.md",
        help="Path to write the report (default: spec_coverage.md)",
    )
    args = parser.parse_args()
    main(args.output)
