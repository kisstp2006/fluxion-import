# SPDX-License-Identifier: MIT OR Apache-2.0
"""A binary FBX written again as ASCII, node for node: how the test set gets
its ASCII files, which Blender does not write.

    python Tools/fbx_to_ascii.py in.fbx out.fbx"""

import base64
import struct
import sys
import zlib

MAGIC = b"Kaydara FBX Binary  \x00"
HEADER_SIZE = 27
WIDE_RECORDS_FROM = 7500
ARRAY_FORMATS = {"f": "f", "d": "d", "l": "q", "i": "i", "b": "B"}
SCALAR_FORMATS = {"Y": "<h", "C": "<B", "I": "<i", "F": "<f", "D": "<d", "L": "<q"}
NAME_SEPARATOR = b"\x00\x01"


class Reader:
    def __init__(self, data):
        self.data = data
        self.version = struct.unpack_from("<I", data, 23)[0]
        self.wide = self.version >= WIDE_RECORDS_FROM

    def node(self, at):
        """The node at `at` and where the next one starts, or None at a list's end."""
        if self.wide:
            end, count, _ = struct.unpack_from("<QQQ", self.data, at)
            at += 24
        else:
            end, count, _ = struct.unpack_from("<III", self.data, at)
            at += 12
        name_length = self.data[at]
        at += 1
        if end == 0:
            return None, at
        name = self.data[at:at + name_length].decode("ascii")
        at += name_length
        properties = []
        for _ in range(count):
            value, at = self.property(at)
            properties.append(value)
        children = []
        while at < end:
            child, at = self.node(at)
            if child is None:
                break
            children.append(child)
        return (name, properties, children), end

    def property(self, at):
        kind = chr(self.data[at])
        at += 1
        if kind in SCALAR_FORMATS:
            layout = SCALAR_FORMATS[kind]
            return (kind, struct.unpack_from(layout, self.data, at)[0]), at + struct.calcsize(layout)
        if kind in "SR":
            length = struct.unpack_from("<I", self.data, at)[0]
            return (kind, self.data[at + 4:at + 4 + length]), at + 4 + length
        if kind in ARRAY_FORMATS:
            count, encoding, length = struct.unpack_from("<III", self.data, at)
            raw = self.data[at + 12:at + 12 + length]
            if encoding == 1:
                raw = zlib.decompress(raw)
            return (kind, list(struct.unpack("<%d%s" % (count, ARRAY_FORMATS[kind]), raw))), at + 12 + length
        raise ValueError("unknown property kind %r at %d" % (kind, at))

    def nodes(self):
        at, out = HEADER_SIZE, []
        while at < len(self.data):
            node, at = self.node(at)
            if node is None:
                break
            out.append(node)
        return out


def number(value):
    return repr(float(value)) if isinstance(value, float) else str(value)


def text(kind, value):
    if kind == "R":
        return '"%s"' % base64.b64encode(value).decode("ascii")
    if NAME_SEPARATOR in value:
        name, kind_name = value.split(NAME_SEPARATOR, 1)
        value = kind_name + b"::" + name
    return '"%s"' % value.decode("utf-8", "replace").replace('"', "&quot;")


def write_node(out, node, depth):
    name, properties, children = node
    indent = "\t" * depth
    array = None
    parts = []
    for kind, value in properties:
        if kind in ARRAY_FORMATS:
            array = value
            parts.append("*%d" % len(value))
        elif kind in "SR":
            parts.append(text(kind, value))
        elif kind == "C":
            parts.append("T" if value else "F")
        else:
            parts.append(number(value))
    line = "%s%s: %s" % (indent, name, ", ".join(parts))
    if array is not None:
        out.append(line + " {")
        out.append("%s\ta: %s" % (indent, ",".join(number(item) for item in array)))
        out.append(indent + "}")
    elif children or not properties:
        out.append(line + " {")
        for child in children:
            write_node(out, child, depth + 1)
        out.append(indent + "}")
    else:
        out.append(line)


def main():
    source, target = sys.argv[1], sys.argv[2]
    with open(source, "rb") as given:
        data = given.read()
    if not data.startswith(MAGIC):
        raise SystemExit("%s is not a binary FBX" % source)
    reader = Reader(data)
    major, minor = reader.version // 1000, reader.version % 1000 // 100
    out = ["; FBX %d.%d.0 project file" % (major, minor), "; ----------------------------------------------------", ""]
    for node in reader.nodes():
        write_node(out, node, 0)
    with open(target, "w", encoding="utf-8", newline="\n") as written:
        written.write("\n".join(out) + "\n")


main()
