// chat_table_parser.c — AI 聊天表格解析与 Flex 布局渲染
#include "chat_table_parser.h"
#include <string.h>
#include <stdio.h>

// ─── 辅助：trim 单元格内容 ───
static void trim_cell(const char *start, const char *end,
                      char *out, int out_sz)
{
    while (start < end && (*start == ' ' || *start == '\t')) start++;
    while (end > start && (*(end - 1) == ' ' || *(end - 1) == '\t')) end--;
    int len = (int)(end - start);
    if (len >= out_sz) len = out_sz - 1;
    if (len > 0) memcpy(out, start, len);
    out[len] = '\0';
}

// ─── 渲染纯文本段落 ───
static void render_text_segment(lv_obj_t *parent, const char *start, int len,
                                 lv_color_t fg, lv_font_t *font)
{
    // 去掉首尾空行和空白
    while (len > 0 && (*start == '\n' || *start == '\r')) { start++; len--; }
    while (len > 0 && (start[len - 1] == '\n' || start[len - 1] == '\r'
                       || start[len - 1] == ' '  || start[len - 1] == '\t')) { len--; }
    if (len <= 0) return;

    // 截断到缓冲区大小（agent_response 上限 2048，安全）
    char buf[2048];
    int copy_len = len < (int)sizeof(buf) - 1 ? len : (int)sizeof(buf) - 1;
    memcpy(buf, start, copy_len);
    buf[copy_len] = '\0';

    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, buf);
    lv_obj_set_width(label, lv_pct(100));
    lv_obj_set_height(label, LV_SIZE_CONTENT);
    lv_obj_set_style_text_color(label, fg, 0);
    if (font) lv_obj_set_style_text_font(label, font, 0);
}

// ─── 渲染表格（传入不含 [TABLE] 标记的纯表格文本） ───
static void render_table(lv_obj_t *parent, const char *content, int len,
                          lv_color_t fg, lv_font_t *font)
{
    if (len <= 0) return;

    // ── 第一遍：统计行/列数，验证列一致性 ──
    int total_rows = 0;
    int cols = 0;
    const char *p = content;
    const char *end = content + len;

    while (p < end && total_rows < TABLE_MAX_ROWS) {
        const char *nl = memchr(p, '\n', end - p);
        if (!nl) nl = end;
        int line_len = (int)(nl - p);
        if (line_len > 0) {
            int pipes = 0;
            for (const char *cp = p; cp < nl; cp++)
                if (*cp == '|') pipes++;
            if (pipes >= 1) {
                int c = pipes + 1;
                if (cols == 0) cols = c;
                // 列数不一致的行跳过（容忍），但不计入行列
                if (c == cols) total_rows++;
            }
        }
        p = nl;
        if (p < end) p++;  // 跳过 \n
    }

    if (cols < 1) cols = 1;
    if (cols > TABLE_MAX_COLS) cols = TABLE_MAX_COLS;
    int rows = total_rows;
    if (rows == 0) return;

    // ── 创建 table wrapper ──
    lv_obj_t *tw = lv_obj_create(parent);
    lv_obj_remove_style_all(tw);
    lv_obj_set_width(tw, lv_pct(100));
    lv_obj_set_height(tw, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(tw, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_radius(tw, 4, 0);
    lv_obj_set_style_clip_corner(tw, true, 0);
    lv_obj_set_style_border_width(tw, 1, 0);
    lv_obj_set_style_border_color(tw, lv_color_hex(0x1E3A4A), 0);
    lv_obj_set_style_pad_all(tw, 0, 0);

    // ── 第二遍：逐行创建 flex row → cell labels ──
    p = content;
    int row_idx = 0;
    int col_pct = 100 / cols;  // 均分列宽

    while (p < end && row_idx < rows) {
        const char *nl = memchr(p, '\n', end - p);
        if (!nl) nl = end;
        int line_len = (int)(nl - p);

        // 跳过空行和列数不一致的行
        if (line_len > 0) {
            int pipes = 0;
            for (const char *cp = p; cp < nl; cp++)
                if (*cp == '|') pipes++;
            if (pipes < 1) { p = nl; if (p < end) p++; continue; }
            if (pipes + 1 != cols) { p = nl; if (p < end) p++; continue; }
        } else {
            p = nl; if (p < end) p++; continue;
        }

        // ── 创建 flex row ──
        lv_obj_t *row = lv_obj_create(tw);
        lv_obj_remove_style_all(row);
        lv_obj_set_width(row, lv_pct(100));
        lv_obj_set_height(row, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_all(row, 4, 0);
        lv_obj_set_style_pad_row(row, 0, 0);
        lv_obj_set_style_pad_column(row, 0, 0);

        // 行背景色
        if (row_idx == 0) {
            lv_obj_set_style_bg_color(row, lv_color_hex(0x1E3A4A), 0);  // 表头深色
        } else if (row_idx % 2 == 1) {
            lv_obj_set_style_bg_color(row, lv_color_hex(0x243B4A), 0);  // 奇数数据行
        } else {
            lv_obj_set_style_bg_color(row, lv_color_hex(0x2A4A5C), 0);  // 偶数数据行（同气泡色）
        }
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);

        // ── 解析行中单元格 ──
        const char *cs = p;
        for (int ci = 0; ci < cols; ci++) {
            const char *ce = memchr(cs, '|', nl - cs);
            if (!ce) ce = nl;  // 最后一列到行尾

            char cell_buf[TABLE_CELL_BUF];
            trim_cell(cs, ce, cell_buf, sizeof(cell_buf));

            lv_obj_t *cell = lv_label_create(row);
            lv_obj_set_width(cell, lv_pct(col_pct));
            lv_obj_set_height(cell, LV_SIZE_CONTENT);
            lv_label_set_text(cell, cell_buf);
            lv_obj_set_style_text_align(cell, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_style_text_color(cell, fg, 0);
            if (font) lv_obj_set_style_text_font(cell, font, 0);

            cs = ce + 1;  // 跳过 |
        }

        row_idx++;
        p = nl;
        if (p < end) p++;
    }
}

// ─── 自动检测 | 分隔表格（无 [TABLE] 标记时的兜底） ───
// 返回 true 表示检测到表格并已渲染，false 表示没有表格
static bool auto_detect_and_render(lv_obj_t *parent, const char *text,
                                    lv_color_t fg, lv_font_t *font)
{
    const char *table_start = NULL;
    int table_cols = 0;
    int table_rows = 0;
    const char *block_end = NULL;   // 表格块结束位置

    const char *p = text;
    const char *cand_start = NULL;
    int cand_cols = 0;
    int cand_rows = 0;

    while (*p) {
        const char *nl = strchr(p, '\n');
        const char *line_end = nl ? nl : p + strlen(p);
        int line_len = (int)(line_end - p);

        if (line_len > 0) {
            int pipes = 0;
            for (const char *cp = p; cp < line_end; cp++)
                if (*cp == '|') pipes++;

            if (pipes >= 1) {
                int c = pipes + 1;
                if (cand_start == NULL) {
                    cand_start = p;
                    cand_cols = c;
                    cand_rows = 1;
                } else if (c == cand_cols) {
                    cand_rows++;
                } else {
                    // 列数变了，如果候选够 2 行则采纳
                    if (cand_rows >= 2) {
                        table_start = cand_start;
                        table_cols = cand_cols;
                        table_rows = cand_rows;
                        block_end = p;  // 表格块结束于此行之前
                        break;
                    }
                    // 重新开始候选
                    cand_start = NULL;
                    cand_cols = 0;
                    cand_rows = 0;
                }
            } else {
                // 非 pipe 行
                if (cand_start != NULL && cand_rows >= 2) {
                    table_start = cand_start;
                    table_cols = cand_cols;
                    table_rows = cand_rows;
                    block_end = p;
                    break;
                }
                cand_start = NULL;
                cand_cols = 0;
                cand_rows = 0;
            }
        }
        // 空行不打断候选（保留原 candidate），但若遇到空行后又是 pipe 行则继续累计

        p = line_end;
        if (*p == '\n') p++;
    }

    // 处理文末的表格候选
    if (table_start == NULL && cand_start != NULL && cand_rows >= 2) {
        table_start = cand_start;
        table_cols = cand_cols;
        table_rows = cand_rows;
        block_end = p;  // 到文本末尾
    }

    if (table_start == NULL || table_rows < 2) return false;

    // ── 找到表格块的真正结尾（连续 pipe 行的结束） ──
    const char *real_end = block_end;
    // block_end 已经指向第一个非表格行或文本末尾，无需再调整
    // 但要去掉表格块末尾可能的多余换行符
    while (real_end > table_start && (*(real_end - 1) == '\n' || *(real_end - 1) == '\r'))
        real_end--;

    // 渲染表格前的文本
    if (table_start > text) {
        render_text_segment(parent, text, (int)(table_start - text), fg, font);
    }

    // 渲染表格
    render_table(parent, table_start, (int)(real_end - table_start), fg, font);

    // 渲染表格后的文本
    if (*block_end) {
        render_text_segment(parent, block_end, (int)strlen(block_end), fg, font);
    }

    return true;
}

// ─── 解析并渲染混合内容（文本 + [TABLE] 块） ───
static void parse_and_render(lv_obj_t *parent, const char *text,
                              lv_color_t fg, lv_font_t *font)
{
    const char *p = text;
    bool has_table_marker = false;

    while (*p) {
        // 查找 [TABLE] 标记
        const char *tag_start = strstr(p, "[TABLE]");
        if (!tag_start) break;

        // 查找对应的 [/TABLE]
        const char *content_start = tag_start + 7;   // 跳过 "[TABLE]"
        // 跳过 [TABLE] 后的换行符
        if (*content_start == '\n') content_start++;
        else if (*content_start == '\r' && *(content_start + 1) == '\n') content_start += 2;

        const char *tag_end = strstr(content_start, "[/TABLE]");
        if (!tag_end) break;  // 未闭合的 [TABLE]，剩余全部当文本处理

        has_table_marker = true;

        // 渲染 [TABLE] 之前的文本段
        if (tag_start > p) {
            render_text_segment(parent, p, (int)(tag_start - p), fg, font);
        }

        // 渲染表格内容（content_start 到 tag_end）
        render_table(parent, content_start, (int)(tag_end - content_start), fg, font);

        // 跳过 [/TABLE]
        p = tag_end + 8;
        if (*p == '\n') p++;
        else if (*p == '\r' && *(p + 1) == '\n') p += 2;
    }

    // 处理剩余文本（或全部文本，如果没有 [TABLE] 标记）
    if (*p) {
        if (has_table_marker) {
            // 有标记：剩余部分直接渲染为文本
            render_text_segment(parent, p, (int)strlen(p), fg, font);
        } else {
            // 无标记：尝试自动检测 pipe 表格
            if (!auto_detect_and_render(parent, p, fg, font)) {
                render_text_segment(parent, p, (int)strlen(p), fg, font);
            }
        }
    }
}

// ─── 公开 API：创建格式化聊天气泡 ───
lv_obj_t *create_formatted_bubble(lv_obj_t *parent, const char *text,
                                  lv_color_t bg, lv_color_t fg,
                                  lv_font_t *font, bool fill_width)
{
    if (!parent || !text || !*text) return NULL;

    // 1. 创建气泡容器
    lv_obj_t *bubble = lv_obj_create(parent);
    if (!bubble) return NULL;

    lv_obj_remove_style_all(bubble);
    lv_obj_set_height(bubble, LV_SIZE_CONTENT);

    if (fill_width) {
        lv_obj_set_width(bubble, lv_pct(100));
    }
    // fill_width=false 时不设宽度，让 LVGL 按内容自动计算

    lv_obj_set_flex_flow(bubble, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(bubble, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    // 2. 气泡容器样式（原 lv_label 气泡的样式平移到容器上）
    lv_obj_set_style_bg_color(bubble, bg, 0);
    lv_obj_set_style_bg_opa(bubble, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(bubble, 10, 0);
    lv_obj_set_style_radius(bubble, 8, 0);
    lv_obj_set_style_pad_row(bubble, 6, 0);   // 段落/表格之间的间距

    // 3. 解析文本并渲染子节点
    parse_and_render(bubble, text, fg, font);

    return bubble;
}
