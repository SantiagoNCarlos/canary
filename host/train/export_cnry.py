#!/usr/bin/env python3
"""AI-2: the .cnry model format (section 4.11 of the brief), writer and reader.

Layout, all little-endian:

    magic        4 bytes  b"CNRY"
    format_ver   u16      1
    n_layers     u16      L
    dims         u16[L+1] e.g. 4, 32, 32, 1
    activations  u8[L]    0 = linear, 1 = tanh
    in_mean      f32[dims[0]]
    in_std       f32[dims[0]]
    out_scale    f32      the output is out_scale * last activation (u_max)
    for each layer i: W_i f32[dims[i+1] * dims[i]] (row-major), b_i f32[dims[i+1]]
    crc32        u32      zlib/IEEE CRC-32 of every byte before it

common/cnry.c parses the same layout and refuses files that do not validate.

SPDX-FileCopyrightText: 2026 Santiago Carlos
SPDX-License-Identifier: Apache-2.0
"""
from __future__ import annotations

import struct
import zlib

import numpy as np

from mlp import MLP

MAGIC = b"CNRY"
FORMAT_VERSION = 1


def to_bytes(model: MLP) -> bytes:
    L = len(model.W)
    out = bytearray()
    out += MAGIC
    out += struct.pack("<HH", FORMAT_VERSION, L)
    out += struct.pack(f"<{L + 1}H", *model.dims)
    out += struct.pack(f"<{L}B", *model.acts)
    out += np.asarray(model.in_mean, "<f4").tobytes()
    out += np.asarray(model.in_std, "<f4").tobytes()
    out += struct.pack("<f", model.out_scale)
    for W, b in zip(model.W, model.b):
        out += np.asarray(W, "<f4").tobytes(order="C")
        out += np.asarray(b, "<f4").tobytes()
    out += struct.pack("<I", zlib.crc32(bytes(out)) & 0xFFFFFFFF)
    return bytes(out)


def from_bytes(data: bytes) -> MLP:
    if len(data) < 12 or data[:4] != MAGIC:
        raise ValueError("bad magic")
    (crc,) = struct.unpack_from("<I", data, len(data) - 4)
    if zlib.crc32(data[:-4]) & 0xFFFFFFFF != crc:
        raise ValueError("bad crc32")
    ver, L = struct.unpack_from("<HH", data, 4)
    if ver != FORMAT_VERSION:
        raise ValueError(f"unsupported format_ver {ver}")
    off = 8
    dims = list(struct.unpack_from(f"<{L + 1}H", data, off))
    off += 2 * (L + 1)
    acts = list(struct.unpack_from(f"<{L}B", data, off))
    off += L

    def take(n):
        nonlocal off
        a = np.frombuffer(data, "<f4", count=n, offset=off).astype(np.float64)
        off += 4 * n
        return a

    in_mean, in_std = take(dims[0]), take(dims[0])
    (out_scale,) = struct.unpack_from("<f", data, off)
    off += 4
    W, b = [], []
    for i in range(L):
        W.append(take(dims[i + 1] * dims[i]).reshape(dims[i + 1], dims[i]))
        b.append(take(dims[i + 1]))
    if off != len(data) - 4:
        raise ValueError("size mismatch")
    return MLP(dims, in_mean, in_std, float(out_scale), W, b, acts)


def save(model: MLP, path) -> None:
    with open(path, "wb") as f:
        f.write(to_bytes(model))


def load(path) -> MLP:
    with open(path, "rb") as f:
        return from_bytes(f.read())
