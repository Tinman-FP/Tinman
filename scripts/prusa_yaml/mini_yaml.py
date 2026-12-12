"""A YAML reader for the subset PrusaSlicer 3.0's vendor presets use (standard library only).

Supported: documents split by "---", block mappings and sequences (a sequence may sit at its
key's indentation), "- key: value" items, comments, single- and double-quoted scalars, plain
scalars typed as in YAML 1.2's core schema, one-line flow sequences, "{}", and literal block
scalars ("|", "|-", "|+"). Anything else raises YamlError naming the file and line, so a new
construct in Prusa's files fails loudly instead of being misread.
"""

import re

__all__ = ["YamlError", "load_all"]


class YamlError(ValueError):
    pass


_INT = re.compile(r"[-+]?[0-9]+$")
_HEX = re.compile(r"0x[0-9a-fA-F]+$")
_FLOAT = re.compile(r"[-+]?(\.[0-9]+|[0-9]+(\.[0-9]*)?)([eE][-+]?[0-9]+)?$")
_ESCAPES = {"n": "\n", "t": "\t", "r": "\r", "0": "\0", '"': '"', "\\": "\\", "/": "/", " ": " "}


def _plain(text):
    if text in ("", "~", "null", "Null", "NULL"):
        return None
    if text in ("true", "True", "TRUE"):
        return True
    if text in ("false", "False", "FALSE"):
        return False
    if _INT.match(text):
        return int(text)
    if _HEX.match(text):
        return int(text, 16)
    if _FLOAT.match(text):
        return float(text)
    return text


class _Parser:
    def __init__(self, lines, first_line, source):
        self.lines, self.first, self.source, self.i = lines, first_line, source, 0
        self.current = 0  # the line being parsed, for error messages

    def error(self, message):
        return YamlError(f"{self.source}:{self.first + self.current + 1}: {message}")

    def next_line(self):
        """Index of the next line with content, skipping blank and comment lines."""
        while self.i < len(self.lines):
            text = self.lines[self.i].strip()
            if text and not text.startswith("#"):
                self.current = self.i
                return self.i
            self.i += 1
        return None

    @staticmethod
    def indent(line):
        return len(line) - len(line.lstrip(" "))

    def document(self):
        i = self.next_line()
        if i is None:
            return None
        value = self.block(self.indent(self.lines[i]))
        if self.next_line() is not None:
            raise self.error("unexpected content after the document's top node")
        return value

    def block(self, indent):
        i = self.next_line()
        line = self.lines[i]
        if "\t" in line[:self.indent(line) + 1]:
            raise self.error("tab in indentation")
        return self.sequence(indent) if self.is_item(line.lstrip(" ")) else self.mapping(indent)

    @staticmethod
    def is_item(text):
        return text == "-" or text.startswith("- ")

    def mapping(self, indent):
        result = {}
        while (i := self.next_line()) is not None:
            line = self.lines[i]
            n = self.indent(line)
            if n < indent:
                break
            if n > indent or self.is_item(line.lstrip(" ")):
                raise self.error("bad indentation")
            key, rest = self.split_key(line[n:])
            self.i += 1
            result[key] = self.value(rest, indent, allow_same_indent_sequence=True)
        return result

    def sequence(self, indent):
        result = []
        while (i := self.next_line()) is not None:
            line = self.lines[i]
            n = self.indent(line)
            if n < indent or not self.is_item(line[n:]):
                if n > indent:
                    raise self.error("bad indentation")
                break
            if n > indent:
                raise self.error("bad indentation")
            content = line[n + 1:]
            stripped = content.lstrip(" ")
            if not stripped or stripped.startswith("#"):
                self.i += 1
                result.append(self.value("", indent, allow_same_indent_sequence=False))
                continue
            column = n + 1 + len(content) - len(stripped)
            if self.key_split_at(stripped) is not None:
                # "- key: value": the item is a mapping whose keys line up with "key".
                self.lines[i] = " " * column + stripped
                result.append(self.mapping(column))
            else:
                self.i += 1
                result.append(self.value(stripped, indent, allow_same_indent_sequence=False))
        return result

    @staticmethod
    def key_split_at(text):
        """Position of the ':' ending a mapping key in text, or None."""
        if text[:1] in ("'", '"'):
            end = _Parser.quoted_end(text)
            return end if end is not None and text[end:end + 1] == ":" and text[end + 1:end + 2] in ("", " ") else None
        if text[:1] in ("[", "{", "|", ">", "#"):
            return None
        m = re.search(r":( |$)", text)
        return m.start() if m else None

    @staticmethod
    def quoted_end(text):
        """Index just past the closing quote of the quoted scalar text starts with."""
        q, j = text[0], 1
        while j < len(text):
            if q == "'" and text[j] == "'":
                if text[j + 1:j + 2] == "'":
                    j += 2
                    continue
                return j + 1
            if q == '"' and text[j] == "\\":
                j += 2
                continue
            if q == '"' and text[j] == '"':
                return j + 1
            j += 1
        return None

    def split_key(self, text):
        at = self.key_split_at(text)
        if at is None:
            raise self.error(f"expected 'key: value', got {text!r}")
        key = self.scalar(text[:at].strip())
        return key, text[at + 1:].strip()

    def value(self, rest, indent, allow_same_indent_sequence):
        if rest[:1] in ("|", ">"):
            return self.block_scalar(rest, indent)
        if rest and not rest.startswith("#"):
            return self.scalar(rest)
        i = self.next_line()
        if i is None:
            return None
        n = self.indent(self.lines[i])
        if n > indent or (allow_same_indent_sequence and n == indent and self.is_item(self.lines[i][n:])):
            return self.block(n)
        return None

    def block_scalar(self, header, indent):
        m = re.match(r"\|([-+]?)([1-9]?)\s*(#.*)?$", header)
        if not m:
            raise self.error(f"unsupported block scalar header {header!r}")
        chomp, explicit = m.group(1), m.group(2)
        start, body = self.i, []
        content_indent = indent + int(explicit) if explicit else None
        while self.i < len(self.lines):
            line = self.lines[self.i]
            if not line.strip():
                body.append("")
                self.i += 1
                continue
            n = self.indent(line)
            if content_indent is None:
                if n <= indent:
                    break
                content_indent = n
            if n < content_indent:
                break
            body.append(line[content_indent:])
            self.i += 1
        if content_indent is None:
            self.i = start
        while body and body[-1] == "" and chomp != "+":
            body.pop()
        # Leave trailing blank lines to the next node unless they belong to a "|+" scalar.
        if chomp != "+":
            while self.i > start and not self.lines[self.i - 1].strip():
                self.i -= 1
        text = "\n".join(body)
        return text if chomp == "-" or not body else text + "\n"

    def scalar(self, text):
        if text[:1] in ("'", '"'):
            end = self.quoted_end(text)
            if end is None:
                raise self.error("unterminated or multi-line quoted scalar")
            tail = text[end:].strip()
            if tail and not tail.startswith("#"):
                raise self.error(f"text after a quoted scalar: {tail!r}")
            return self.unquote(text[:end])
        if text.startswith("["):
            return self.flow_sequence(text)
        if text.startswith("{"):
            if re.match(r"\{\s*\}\s*(#.*)?$", text):
                return {}
            raise self.error("flow mappings other than {} are not supported")
        if text[:1] in ("&", "*", "!", "%", "@", "`"):
            raise self.error(f"unsupported YAML construct {text!r}")
        return _plain(re.split(r"\s+#", text, maxsplit=1)[0].strip())

    def unquote(self, text):
        q, inner = text[0], text[1:-1]
        if q == "'":
            return inner.replace("''", "'")
        out, j = [], 0
        while j < len(inner):
            c = inner[j]
            if c != "\\":
                out.append(c)
                j += 1
                continue
            e = inner[j + 1:j + 2]
            if e == "u":
                out.append(chr(int(inner[j + 2:j + 6], 16)))
                j += 6
            elif e in _ESCAPES:
                out.append(_ESCAPES[e])
                j += 2
            else:
                raise self.error(f"unsupported escape \\{e}")
        return "".join(out)

    def flow_sequence(self, text):
        items, j, current = [], 1, ""
        while j < len(text):
            c = text[j]
            if c in ("'", '"'):
                end = self.quoted_end(text[j:])
                if end is None:
                    raise self.error("unterminated quoted scalar in a flow sequence")
                current += text[j:j + end]
                j += end
                continue
            if c in "[{":
                raise self.error("nested flow collections are not supported")
            if c in ",]":
                if current.strip():
                    items.append(self.scalar(current.strip()))
                elif c == ",":
                    raise self.error("empty entry in a flow sequence")
                current = ""
                if c == "]":
                    tail = text[j + 1:].strip()
                    if tail and not tail.startswith("#"):
                        raise self.error(f"text after a flow sequence: {tail!r}")
                    return items
            else:
                current += c
            j += 1
        raise self.error("flow sequences must end on the line they start")


def load_all(text, source="<yaml>"):
    """Every document of text, in order; empty documents are skipped."""
    docs, start, lines = [], 0, text.splitlines()
    bounds = [i for i, line in enumerate(lines) if re.match(r"---\s*(#.*)?$", line)] + [len(lines)]
    for end in bounds:
        doc = _Parser(lines[start:end], start, source).document()
        if doc is not None:
            docs.append(doc)
        start = end + 1
    return docs
