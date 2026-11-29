/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 单生产者的网络字节流；后台永不碰卡。/ A single-producer network stream; the worker never touches the card.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "font_download.h"

typedef struct font_stream font_stream_t;

/// 从指定偏移发起请求。/ Request the font starting at offset.
font_stream_t* font_stream_start(unsigned offset);
/// 只交付请求偏移以后的新字节。/ Deliver only new bytes after the requested offset.
size_t font_stream_read(font_stream_t* stream, void* buf, size_t size);
/// 仅在所有接收数据都已交付后返回最终状态，成功用 INSTALLED 表示。/ Return the final result only after draining; INSTALLED means the body is complete.
font_download_state_t font_stream_state(font_stream_t* stream);
/// 与网络工作脱离；在途请求停止后自行释放。/ Detach; the worker releases its reference once it stops.
void font_stream_close(font_stream_t* stream);
