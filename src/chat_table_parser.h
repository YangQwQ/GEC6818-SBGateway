#ifndef CHAT_TABLE_PARSER_H
#define CHAT_TABLE_PARSER_H

#include "lvgl/lvgl.h"

// 表格安全边界，防止 AI 输出超大表格导致对象爆炸
#define TABLE_MAX_COLS  8
#define TABLE_MAX_ROWS  16

// 单元格文本缓冲区大小
#define TABLE_CELL_BUF  64

/**
 * 创建格式化聊天气泡容器。
 *
 * 解析 text 中的 [TABLE]...[/TABLE] 标记块或自动检测 | 分隔的表格数据，
 * 渲染为 flex column 容器内的段落标签和 flex 表格。
 *
 * @param parent     父容器（ui_AgentChatContainer）
 * @param text       响应文本（可含 [TABLE] 标记）
 * @param bg_color   气泡背景色
 * @param text_color 文字颜色
 * @param font       字体指针（NULL 用 LVGL 默认）
 * @param fill_width true=100% 容器宽度（AI 回复），false=自适应宽度（用户消息）
 * @return           气泡容器指针，parent 或 text 无效时返回 NULL
 */
lv_obj_t *create_formatted_bubble(lv_obj_t *parent, const char *text,
                                  lv_color_t bg_color, lv_color_t text_color,
                                  lv_font_t *font, bool fill_width);

#endif
