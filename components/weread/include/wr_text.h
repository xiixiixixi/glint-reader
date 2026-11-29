/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 章节正文转纯文本：出版书的 XHTML 去标签、解实体、按块分段；网文 TXT 规范化换行。
 * 纯 C、无平台依赖，主机测试与设备共用同一份。
 *
 * Chapter content to plain text: strip tags, decode entities and split blocks
 * for EPUB-format XHTML; normalize line breaks for TXT-format novels.
 * Portable C shared by host tests and the device.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// XHTML 转纯文本。输出每段一行、段首两个全角空格、标题不缩进，图片留“［图片］”占位，
/// 不含空行，以换行结尾。out 容量建议不小于 2*len+64；不足或参数无效返回 0。
/// XHTML to plain text. One paragraph per line with a two-ideographic-space indent,
/// headings unindented, "［图片］" for images, no blank lines, newline-terminated.
/// out should hold at least 2*len+64; returns 0 when it is too small or inputs are invalid.
size_t wr_xhtml_to_text(const char* in, size_t len, char* out, size_t cap);

/// 网文 TXT 规范化：CRLF/CR 统一为 LF，去 BOM、空行与行尾空白。out 容量须不小于 len+1。
/// TXT normalization: CRLF/CR to LF, dropping the BOM, blank lines and trailing spaces.
/// out must hold at least len+1 bytes.
size_t wr_txt_normalize(const char* in, size_t len, char* out, size_t cap);

/// 文本的 UTF-16 码元长度（代理对计 2），用于上报章节内位置。
/// UTF-16 code-unit length (surrogate pairs count as 2), used for chapter offsets in reports.
size_t wr_utf16_length(const char* s, size_t len);

/// 读一个 UTF-8 码点；非法时按单字节处理并给出 U+FFFD。
/// Read one UTF-8 code point; invalid bytes consume one byte and yield U+FFFD.
size_t wr_utf8_next(const char* s, size_t remaining, uint32_t* codepoint);

#ifdef __cplusplus
}
#endif
