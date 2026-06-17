// http_client.h - 轻量级HTTP/HTTPS客户端
#ifndef HTTP_CLIENT_H
#define HTTP_CLIENT_H

#include <stdbool.h>
#include <stddef.h>

// mbedTLS 全局初始化（程序启动时调用一次）
bool http_client_global_init(void);
void http_client_global_cleanup(void);

// HTTP响应结构
typedef struct {
    int status_code;
    char *body;
    size_t body_len;
    char *headers;
} http_response_t;

// HTTP请求类型
typedef enum {
    HTTP_GET,
    HTTP_POST,
    HTTP_PUT,
    HTTP_DELETE
} http_method_t;

/**
 * 发送HTTP请求
 * @param method 请求方法
 * @param url 完整URL (http://host:port/path)
 * @param headers 额外的请求头（可为NULL），格式：每行一个头，用\r\n分隔
 * @param body 请求体（可为NULL）
 * @param timeout_sec 超时秒数
 * @return 响应对象指针，使用后需调用http_response_free释放
 */
http_response_t* http_request(http_method_t method, 
                               const char *url,
                               const char *headers,
                               const char *body,
                               int timeout_sec);

/**
 * 释放响应对象
 */
void http_response_free(http_response_t *response);

/**
 * 便捷函数：POST JSON数据
 */
http_response_t* http_post_json(const char *url, 
                                const char *json_data,
                                const char *extra_headers,
                                int timeout_sec);

/**
 * 便捷函数：GET请求
 */
http_response_t* http_get(const char *url,
                          const char *headers,
                          int timeout_sec);

#endif // HTTP_CLIENT_H