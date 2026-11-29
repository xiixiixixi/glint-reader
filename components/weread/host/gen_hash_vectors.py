#!/usr/bin/env python3
"""Regenerate test_vectors.h from Python's hashlib (host tests only)."""
import hashlib

sizes = list(range(0, 131)) + [200, 255, 256, 511, 512, 1000, 4096, 10000, 65536]
x = 12345
stream = bytearray()
while len(stream) < max(sizes):
    x = (x * 1103515245 + 12345) & 0xffffffff
    stream.append((x >> 16) & 0xff)
rows = [(k, hashlib.md5(stream[:k]).hexdigest(), hashlib.sha256(stream[:k]).hexdigest()) for k in sizes]
with open("test_vectors.h", "w") as f:
    f.write('''/*
 * 由 gen_hash_vectors.py 对 hashlib 的结果生成，供主机测试对照。
 * Generated from Python hashlib results by gen_hash_vectors.py for host tests.
 */
#pragma once
#include <stdint.h>
typedef struct { uint32_t len; const char* md5; const char* sha256; } wr_hash_vector_t;
static const wr_hash_vector_t k_hash_vectors[] = {
''')
    for k, m, s in rows:
        f.write('    {%d, "%s", "%s"},\n' % (k, m, s))
    f.write('};\n')
print(len(rows), "vectors")
